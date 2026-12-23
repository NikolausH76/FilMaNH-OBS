// Tests the FilMaNH connection without OBS. Pairing is stored in a file (FILMANH_OBS_PAIRING_FILE, default
// $TMPDIR/filmanh-obs-test-pairing.json), never in the keychain, so the plugin's own pairing is untouched.
//
//   filmanh-client-test probe <host> <port> <sha256>   GET /v1/state without token, expects HTTP 401
//   filmanh-client-test pair "<filmanh://pair?...>"    pair (e.g. with tools/mock-filmanh.py)
//   filmanh-client-test poll [seconds]                 poll and print the state
//   filmanh-client-test unpair                         unpair
//   filmanh-client-test qr "<link>"                    render a QR code and detect it again
//   filmanh-client-test window                         read the pairing QR code from the FilMaNH window

#import <CoreImage/CoreImage.h>
#import <Foundation/Foundation.h>

#include "../src/clipboard-link.h"
#include "../src/window-qr.h"
#include "filmanh-client.h"

#include <chrono>
#include <cstdio>
#include <thread>

using namespace filmanh;

static const char *link_text(Link l)
{
	switch (l) {
	case Link::Unpaired:
		return "Unpaired";
	case Link::Connecting:
		return "Connecting";
	case Link::Online:
		return "Online";
	case Link::Unreachable:
		return "Unreachable";
	case Link::Revoked:
		return "Revoked";
	case Link::Foreign:
		return "Foreign";
	}
	return "?";
}

static const char *pair_text(PairResult r)
{
	switch (r) {
	case PairResult::Ok:
		return "Ok";
	case PairResult::InvalidLink:
		return "InvalidLink";
	case PairResult::NotLocal:
		return "NotLocal";
	case PairResult::Unreachable:
		return "Unreachable";
	case PairResult::Foreign:
		return "Foreign";
	case PairResult::Closed:
		return "Closed";
	case PairResult::Failed:
		return "Failed";
	case PairResult::Storage:
		return "Storage";
	case PairResult::Cancelled:
		return "Cancelled";
	}
	return "?";
}

int main(int argc, char **argv)
{
	@autoreleasepool {
		if (argc < 2) {
			fprintf(stderr, "Aufruf: %s probe|pair|poll|unpair|qr …\n", argv[0]);
			return 2;
		}
		std::string cmd = argv[1];
		setvbuf(stdout, nullptr, _IOLBF, 0); // also when a test reads the output

		if (cmd == "probe" && argc >= 5) {
			ProbeResult r = probe(argv[2], atoi(argv[3]), argv[4]);
			printf("erreicht=%d fremdes_zertifikat=%d http=%ld fehler=%s\n", r.reached, r.foreign, r.status,
			       r.error.c_str());
			return r.reached && r.status == 401 ? 0 : 1;
		}

		if (cmd == "qr" && argc >= 3) {
			// Mimic the FilMaNH pairing dialog: 440 px code with a white margin in a large dark window
			CIFilter *gen = [CIFilter filterWithName:@"CIQRCodeGenerator"];
			[gen setValue:[@(argv[2]) dataUsingEncoding:NSUTF8StringEncoding] forKey:@"inputMessage"];
			[gen setValue:@"M" forKey:@"inputCorrectionLevel"];
			CIImage *code = gen.outputImage;
			const CGFloat side = 440;
			code = [code imageByApplyingTransform:CGAffineTransformMakeScale(side / code.extent.size.width,
											   side / code.extent.size.height)];
			CIContext *ctx = [CIContext context];
			CGImageRef qr = [ctx createCGImage:code fromRect:code.extent];
			CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
			CGContextRef win = CGBitmapContextCreate(nullptr, 2400, 1600, 8, 0, space,
								 (uint32_t)kCGImageAlphaPremultipliedLast);
			CGContextSetRGBFillColor(win, 0.11, 0.12, 0.14, 1);
			CGContextFillRect(win, CGRectMake(0, 0, 2400, 1600));
			CGContextSetRGBFillColor(win, 1, 1, 1, 1);
			CGContextFillRect(win, CGRectMake(980, 560, side + 56, side + 56));
			CGContextSetInterpolationQuality(win, kCGInterpolationNone);
			CGContextDrawImage(win, CGRectMake(1008, 588, side, side), qr);
			CGImageRef img = CGBitmapContextCreateImage(win);
			std::string found = pair_link_in_image(img);
			CGImageRelease(img);
			CGContextRelease(win);
			CGColorSpaceRelease(space);
			CGImageRelease(qr);
			printf("erkannt: %s\n", found == argv[2] ? "ja, Link stimmt" : found.empty() ? "nein" : "falscher Inhalt");
			return found == argv[2] ? 0 : 1;
		}

		if (cmd == "window") {
			if (!CGPreflightScreenCaptureAccess()) {
				printf("Dieses Programm darf den Bildschirm nicht aufnehmen – Test übersprungen (kein Dialog).\n");
				return 3;
			}
			WindowScanResult r = pair_link_from_filmanh_window();
			const char *names[] = {"Found", "NoWindow", "NoQr", "NoPermission", "Failed"};
			// Do not print the link: it contains the pairing secret
			printf("Fenster von FilMaNH: %s %s\n", names[(int)r.result], r.detail.c_str());
			return r.result == WindowScan::Found ? 0 : 1;
		}

		Client &client = Client::shared();
		const char *file = getenv("FILMANH_OBS_PAIRING_FILE");
		client.set_storage_file(file ? file
					     : [NSTemporaryDirectory() stringByAppendingPathComponent:@"filmanh-obs-test-pairing.json"]
						       .UTF8String);
		client.start("de");

		int rc = 0;
		if (cmd == "pair" && argc >= 3) {
			PairOutcome out = client.pair(argv[2], "OBS Studio (Test)");
			printf("pair: %s computer=%s message=%s\n", pair_text(out.result), out.computer.c_str(),
			       out.message.c_str());
			rc = out.result == PairResult::Ok ? 0 : 1;
		} else if (cmd == "poll") {
			int seconds = argc >= 3 ? atoi(argv[2]) : 6;
			auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
			uint64_t seen = 0;
			while (std::chrono::steady_clock::now() < end) {
				std::this_thread::sleep_for(std::chrono::milliseconds(250));
				if (client.generation() == seen)
					continue;
				seen = client.generation();
				Status st = client.status();
				printf("status=%s computer=%s detail=%s\n", link_text(st.link), st.computer.c_str(),
				       st.detail.c_str());
				if (auto snap = client.snapshot()) {
					printf("  FilMaNH %s, %zu Spulen\n", snap->version.c_str(), snap->spools.size());
					for (const auto &p : snap->printers)
						printf("  %-16s %-8s verbunden=%d %3d %% noch %d min Schicht %d/%d Auftrag=%s\n",
						       p.name.c_str(), p.state.c_str(), p.connected, p.percent.value_or(-1),
						       p.remaining_min.value_or(-1), p.layer.value_or(-1),
						       p.total_layers.value_or(-1), p.job.c_str());
				}
			}
			rc = client.status().link == Link::Online ? 0 : 1;
		} else if (cmd == "unpair") {
			std::this_thread::sleep_for(std::chrono::milliseconds(300));
			client.unpair();
			printf("getrennt\n");
		} else {
			fprintf(stderr, "Unbekannter Befehl\n");
			rc = 2;
		}
		client.stop();
		return rc;
	}
}
