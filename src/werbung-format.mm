#include "werbung-format.h"
#include "utf8.h"

#import <Foundation/Foundation.h>

#include <cctype>
#include <cmath>
#include <cstdlib>

namespace filmanh_obs {

namespace {

std::string utf8(NSString *s)
{
	const char *c = s.UTF8String;
	return c ? c : "";
}

bool currency_code(const std::string &c)
{
	return c.size() == 3 && std::isupper((unsigned char)c[0]) && std::isupper((unsigned char)c[1]) &&
	       std::isupper((unsigned char)c[2]);
}

} // namespace

std::string format_money(int64_t minor, const std::string &currency)
{
	@autoreleasepool {
		NSNumberFormatter *f = [NSNumberFormatter new];
		f.locale = NSLocale.currentLocale;
		NSDecimalNumber *value = [NSDecimalNumber decimalNumberWithMantissa:(unsigned long long)std::llabs(minor)
									   exponent:-2
									 isNegative:minor < 0];
		if (currency_code(currency)) {
			f.numberStyle = NSNumberFormatterCurrencyStyle;
			f.currencyCode = [NSString stringWithUTF8String:currency.c_str()];
			f.minimumFractionDigits = 2;
			f.maximumFractionDigits = 2;
			return utf8([f stringFromNumber:value]);
		}
		f.numberStyle = NSNumberFormatterDecimalStyle;
		f.minimumFractionDigits = 2;
		f.maximumFractionDigits = 2;
		std::string out = utf8([f stringFromNumber:value]);
		if (!currency.empty())
			out += " " + filmanh::cut_utf8(currency, 8);
		return out;
	}
}

std::string format_grams(double grams)
{
	if (!std::isfinite(grams) || grams <= 0)
		return {};
	@autoreleasepool {
		NSNumberFormatter *f = [NSNumberFormatter new];
		f.locale = NSLocale.currentLocale;
		f.numberStyle = NSNumberFormatterDecimalStyle;
		f.maximumFractionDigits = grams < 10 ? 1 : 0;
		f.minimumFractionDigits = 0;
		return utf8([f stringFromNumber:@(grams)]) + " g";
	}
}

} // namespace filmanh_obs
