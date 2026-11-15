#include "realistic-render.h"

#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <SceneKit/SceneKit.h>

#include <algorithm>
#include <cctype>
#include <cmath>

namespace filmanh_obs {
namespace {

constexpr size_t kMaxSegments = 1500000; // larger prints keep the line view (memory)
constexpr int kSupersample = 4;          // layers are about a pixel high: average them instead of flickering
constexpr float kLineWidth = 0.44f, kLayerHeight = 0.2f;

CF_RETURNS_RETAINED CGColorRef color_of(const std::string &hex)
{
	std::string h = !hex.empty() && hex[0] == '#' ? hex.substr(1) : hex;
	bool ok = h.size() == 6 || h.size() == 8;
	for (char c : h)
		ok = ok && std::isxdigit(static_cast<unsigned char>(c));
	if (!ok)
		return CGColorCreateSRGB(0.55, 0.55, 0.55, 1);
	const unsigned long v = std::stoul(h.substr(0, 6), nullptr, 16);
	CGFloat r = ((v >> 16) & 255) / 255.0, g = ((v >> 8) & 255) / 255.0, b = (v & 255) / 255.0;
	// Black filament would vanish on the black thumbnail; lift it just enough for the light to show the shape
	const CGFloat lum = 0.299 * r + 0.587 * g + 0.114 * b;
	if (lum < 0.1)
		r += 0.1 - lum, g += 0.1 - lum, b += 0.1 - lum;
	return CGColorCreateSRGB(r, g, b, 1);
}

// Studio environment for reflections (equirectangular): bright top, warm horizon, dark floor, a soft box
// front left
CF_RETURNS_RETAINED CGImageRef environment()
{
	const size_t w = 512, h = 256;
	std::vector<uint8_t> px(w * h * 4);
	for (size_t y = 0; y < h; y++)
		for (size_t x = 0; x < w; x++) {
			const double t = double(y) / (h - 1);
			double r, g, b;
			if (t < 0.5) {
				const double k = std::pow(1 - t * 2, 1.5);
				r = 0.25 + 0.75 * k, g = 0.25 + 0.72 * k, b = 0.27 + 0.68 * k;
			} else {
				const double k = std::pow((t - 0.5) * 2, 0.7);
				r = 0.25 * (1 - k) + 0.04 * k, g = 0.20 * (1 - k) + 0.03 * k, b = 0.15 * (1 - k) + 0.03 * k;
			}
			const double dx = (x - w * 0.30) / (w * 0.10), dy = (y - h * 0.30) / (h * 0.14);
			const double box = std::exp(-(dx * dx + dy * dy));
			uint8_t *p = &px[(y * w + x) * 4];
			p[0] = uint8_t(std::min(255.0, (r + box * 1.2) * 255));
			p[1] = uint8_t(std::min(255.0, (g + box * 1.2) * 255));
			p[2] = uint8_t(std::min(255.0, (b + box * 1.15) * 255));
			p[3] = 255;
		}
	CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
	CGContextRef c = CGBitmapContextCreate(px.data(), w, h, 8, w * 4, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
	CGImageRef img = c ? CGBitmapContextCreateImage(c) : nullptr;
	if (c)
		CGContextRelease(c);
	CGColorSpaceRelease(cs);
	return img;
}

// Strands as flat-faced bands (one normal per face): stacked layers form smooth walls, neighbouring segments are
// mitred. Outer walls get both sides and the top; inner walls and surfaces only the top (their sides are covered).
struct Mesh {
	std::vector<float> pos, nrm;
	std::vector<std::vector<uint32_t>> idx;
	float min[3] = {1e9f, 1e9f, 1e9f}, max[3] = {-1e9f, -1e9f, -1e9f};
};

void build(const filmanh::Toolpath &t, Mesh &m)
{
	using filmanh::path_kind::OUTER;
	using filmanh::path_kind::TOWER;
	float s[6];
	for (size_t i = 0; i < t.segments; i++) {
		if (t.kind[i] == TOWER)
			continue;
		t.segment(i, s);
		for (int e = 0; e < 2; e++)
			for (int a = 0; a < 3; a++)
				m.min[a] = std::min(m.min[a], s[e * 3 + a]), m.max[a] = std::max(m.max[a], s[e * 3 + a]);
	}
	const float cx = (m.min[0] + m.max[0]) / 2, cy = (m.min[1] + m.max[1]) / 2;
	const float lh = kLayerHeight * float(std::max<uint32_t>(1, t.every)), hw = kLineWidth / 2;
	m.idx.resize(256);
	uint8_t cur = 0;
	auto quad = [&](const float (&q)[4][3], float nx, float ny, float nz) {
		const uint32_t base = uint32_t(m.pos.size() / 3);
		for (const auto &v : q) {
			m.pos.insert(m.pos.end(), {v[0], v[1], v[2]});
			m.nrm.insert(m.nrm.end(), {nx, ny, nz});
		}
		m.idx[cur].insert(m.idx[cur].end(), {base, base + 1, base + 2, base, base + 2, base + 3});
	};
	// Print (x, y, z up) → SceneKit (x, z, -y), centered; y = middle of the strand
	auto planar = [&](size_t i, float &x0, float &z0, float &x1, float &z1, float &y) {
		t.segment(i, s);
		x0 = s[0] - cx, z0 = -(s[1] - cy), x1 = s[3] - cx, z1 = -(s[4] - cy), y = s[2] - lh / 2;
	};
	auto joined = [&](size_t a, size_t b) {
		const int16_t *qa = &t.coords[a * 6], *qb = &t.coords[b * 6];
		return t.kind[a] != TOWER && t.kind[b] != TOWER && qa[3] == qb[0] && qa[4] == qb[1] && qa[5] == qb[2];
	};
	auto side_of = [](float x0, float z0, float x1, float z1, float &sx, float &sz) {
		const float dx = x1 - x0, dz = z1 - z0, l = std::sqrt(dx * dx + dz * dz);
		if (l < 1e-4f)
			return false;
		sx = -dz / l, sz = dx / l;
		return true;
	};
	for (size_t i = 0; i < t.segments; i++) {
		if (t.kind[i] == TOWER)
			continue;
		cur = t.filament[i];
		float ax, az, bx, bz, y, sx, sz;
		planar(i, ax, az, bx, bz, y);
		if (!side_of(ax, az, bx, bz, sx, sz))
			continue;
		auto miter = [&](size_t other, float &ox, float &oz) {
			float x0, z0, x1, z1, oy, qx, qz;
			planar(other, x0, z0, x1, z1, oy);
			ox = sx, oz = sz;
			if (!side_of(x0, z0, x1, z1, qx, qz))
				return;
			float mx = sx + qx, mz = sz + qz;
			const float ml = std::sqrt(mx * mx + mz * mz);
			if (ml < 1e-3f)
				return;
			mx /= ml, mz /= ml;
			const float d = mx * sx + mz * sz;
			if (d < 0.35f)
				return; // very sharp turn: plain end
			ox = mx / d, oz = mz / d;
		};
		float oax = sx, oaz = sz, obx = sx, obz = sz;
		if (i > 0 && joined(i - 1, i))
			miter(i - 1, oax, oaz);
		if (i + 1 < t.segments && joined(i, i + 1))
			miter(i + 1, obx, obz);
		const float y0 = y - lh / 2, y1 = y + lh / 2;
		const float Apx = ax + oax * hw, Apz = az + oaz * hw, Amx = ax - oax * hw, Amz = az - oaz * hw;
		const float Bpx = bx + obx * hw, Bpz = bz + obz * hw, Bmx = bx - obx * hw, Bmz = bz - obz * hw;
		if (t.kind[i] == OUTER) {
			quad({{Apx, y0, Apz}, {Bpx, y0, Bpz}, {Bpx, y1, Bpz}, {Apx, y1, Apz}}, sx, 0, sz);
			quad({{Amx, y0, Amz}, {Amx, y1, Amz}, {Bmx, y1, Bmz}, {Bmx, y0, Bmz}}, -sx, 0, -sz);
		}
		quad({{Amx, y1, Amz}, {Apx, y1, Apz}, {Bpx, y1, Bpz}, {Bmx, y1, Bmz}}, 0, 1, 0);
	}
}

SCNNode *light(SCNScene *scene, SCNLightType type, CGColorRef color, CGFloat intensity, SCNVector3 at,
	       SCNVector3 target)
{
	SCNLight *l = [SCNLight light];
	l.type = type;
	l.color = (__bridge id)color;
	l.intensity = intensity;
	SCNNode *n = [SCNNode node];
	n.light = l;
	n.position = at;
	[scene.rootNode addChildNode:n];
	[n lookAt:target]; // a look-at constraint is not applied when rendering offscreen
	return n;
}

} // namespace

bool render_realistic(const filmanh::Toolpath &t, const std::vector<std::string> &colors, uint32_t width,
		      uint32_t height, std::vector<uint8_t> &rgba, std::string &error)
{
	if (!width || !height || t.segments == 0) {
		error = "kein Modell";
		return false;
	}
	if (t.segments > kMaxSegments) {
		error = "Modell zu groß";
		return false;
	}
	@autoreleasepool {
		id<MTLDevice> device = MTLCreateSystemDefaultDevice();
		if (!device) {
			error = "kein Metal-Gerät";
			return false;
		}
		Mesh m;
		build(t, m);
		if (m.pos.empty()) {
			error = "kein Modell";
			return false;
		}

		// The data stays alive until the snapshot is taken (no copies of large prints)
		NSData *pd = [NSData dataWithBytesNoCopy:m.pos.data() length:m.pos.size() * 4 freeWhenDone:NO];
		NSData *nd = [NSData dataWithBytesNoCopy:m.nrm.data() length:m.nrm.size() * 4 freeWhenDone:NO];
		SCNGeometrySource *vs = [SCNGeometrySource geometrySourceWithData:pd semantic:SCNGeometrySourceSemanticVertex
								      vectorCount:NSInteger(m.pos.size() / 3)
								  floatComponents:YES componentsPerVector:3
								bytesPerComponent:4 dataOffset:0 dataStride:12];
		SCNGeometrySource *ns = [SCNGeometrySource geometrySourceWithData:nd semantic:SCNGeometrySourceSemanticNormal
								      vectorCount:NSInteger(m.nrm.size() / 3)
								  floatComponents:YES componentsPerVector:3
								bytesPerComponent:4 dataOffset:0 dataStride:12];
		NSMutableArray *elements = [NSMutableArray array], *materials = [NSMutableArray array];
		for (size_t f = 0; f < m.idx.size(); f++) {
			if (m.idx[f].empty())
				continue;
			NSData *id_ = [NSData dataWithBytesNoCopy:m.idx[f].data() length:m.idx[f].size() * 4 freeWhenDone:NO];
			[elements addObject:[SCNGeometryElement geometryElementWithData:id_
									  primitiveType:SCNGeometryPrimitiveTypeTriangles
									 primitiveCount:NSInteger(m.idx[f].size() / 3)
									  bytesPerIndex:4]];
			SCNMaterial *plastic = [SCNMaterial material];
			plastic.lightingModelName = SCNLightingModelPhysicallyBased;
			CGColorRef c = color_of(f < colors.size() ? colors[f] : std::string());
			plastic.diffuse.contents = (__bridge id)c;
			CGColorRelease(c);
			plastic.roughness.contents = @0.3;
			plastic.metalness.contents = @0.0;
			[materials addObject:plastic];
		}
		SCNGeometry *geo = [SCNGeometry geometryWithSources:@[vs, ns] elements:elements];
		geo.materials = materials;

		SCNScene *scene = [SCNScene scene];
		CGColorRef clear = CGColorCreateSRGB(0, 0, 0, 0);
		scene.background.contents = (__bridge id)clear;
		CGColorRelease(clear);
		CGImageRef env = environment();
		scene.lightingEnvironment.contents = (__bridge id)env;
		scene.lightingEnvironment.intensity = 0.4;
		[scene.rootNode addChildNode:[SCNNode nodeWithGeometry:geo]];

		// Floor that only catches the shadow (the thumbnail's background shows through)
		SCNFloor *floor = [SCNFloor floor];
		floor.reflectivity = 0;
		SCNMaterial *fm = [SCNMaterial material];
		fm.lightingModelName = SCNLightingModelShadowOnly;
		floor.materials = @[fm];
		[scene.rootNode addChildNode:[SCNNode nodeWithGeometry:floor]];

		const float sx = m.max[0] - m.min[0], sy = m.max[1] - m.min[1], sz = m.max[2];
		const float radius = std::max(1.0f, 0.5f * std::sqrt(sx * sx + sy * sy + sz * sz));
		const SCNVector3 center = SCNVector3Make(0, sz * 0.5f, 0);
		const float R = radius * 3;

		// Key light from front left with a soft shadow, bronze rim from behind right (as the thumbnail's glow),
		// a little cool fill
		CGColorRef white = CGColorCreateSRGB(1, 1, 1, 1), bronze = CGColorCreateSRGB(0.95, 0.68, 0.36, 1),
			   cool = CGColorCreateSRGB(0.75, 0.82, 1, 1), shade = CGColorCreateSRGB(0, 0, 0, 0.8);
		SCNNode *key = light(scene, SCNLightTypeDirectional, white, 1100, SCNVector3Make(-R * 0.9, R * 0.9, R * 0.5),
				     center);
		key.light.castsShadow = YES;
		key.light.shadowMode = SCNShadowModeForward; // deferred shadows don't show on the floor offscreen
		key.light.automaticallyAdjustsShadowProjection = NO;
		key.light.shadowRadius = 16;
		key.light.shadowSampleCount = 32;
		key.light.shadowMapSize = CGSizeMake(4096, 4096);
		key.light.shadowColor = (__bridge id)shade;
		key.light.orthographicScale = radius * 1.6;
		key.light.zNear = 1;
		key.light.zFar = radius * 8;
		light(scene, SCNLightTypeDirectional, bronze, 1100, SCNVector3Make(R * 0.8, R * 0.5, -R), center);
		light(scene, SCNLightTypeDirectional, cool, 60, SCNVector3Make(-R * 0.9, R * 0.1, R * 0.5), center);
		CGColorRelease(white);
		CGColorRelease(bronze);
		CGColorRelease(cool);
		CGColorRelease(shade);

		// Camera front left, slightly from above, the whole model in view
		SCNCamera *cam = [SCNCamera camera];
		cam.fieldOfView = 26;
		cam.wantsHDR = YES;
		cam.wantsExposureAdaptation = NO;
		cam.bloomIntensity = 0.15;
		cam.bloomThreshold = 0.9;
		cam.zNear = radius * 0.1;
		cam.zFar = radius * 20;
		const double vfov = cam.fieldOfView * M_PI / 180;
		const double hfov = 2 * std::atan(std::tan(vfov / 2) * double(width) / height);
		const double dist = radius / std::sin(std::min(vfov, hfov) / 2) * 0.98;
		const double yaw = -32 * M_PI / 180, pitch = 24 * M_PI / 180;
		SCNNode *camNode = [SCNNode node];
		camNode.camera = cam;
		camNode.position = SCNVector3Make(dist * std::cos(pitch) * std::sin(yaw), center.y + dist * std::sin(pitch),
						  dist * std::cos(pitch) * std::cos(yaw));
		[scene.rootNode addChildNode:camNode];
		[camNode lookAt:center];

		SCNRenderer *renderer = [SCNRenderer rendererWithDevice:device options:nil];
		renderer.scene = scene;
		renderer.pointOfView = camNode;
		NSImage *shot = [renderer snapshotAtTime:0
						withSize:CGSizeMake(width * kSupersample, height * kSupersample)
					antialiasingMode:SCNAntialiasingModeMultisampling4X];
		CGImageRelease(env);
		CGImageRef big = [shot CGImageForProposedRect:nullptr context:nil hints:nil];
		if (!big) {
			error = "Rendern fehlgeschlagen";
			return false;
		}
		rgba.assign(size_t(width) * height * 4, 0);
		CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
		CGContextRef c = CGBitmapContextCreate(rgba.data(), width, height, 8, size_t(width) * 4, cs,
						       (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
		CGColorSpaceRelease(cs);
		if (!c) {
			error = "Rendern fehlgeschlagen";
			return false;
		}
		CGContextSetInterpolationQuality(c, kCGInterpolationHigh);
		CGContextDrawImage(c, CGRectMake(0, 0, width, height), big);
		CGContextRelease(c);
		return true;
	}
}

} // namespace filmanh_obs
