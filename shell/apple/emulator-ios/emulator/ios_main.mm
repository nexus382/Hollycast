/*
	Copyright 2021 flyinghead
	Portions Copyright 2026 The Hollycast Authors
	Copyright (c) 2014 Karen Tsai (angelXwind). All rights reserved.

	This file is part of Flycast.

	Flycast is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 2 of the License, or
	(at your option) any later version.

	Flycast is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
*/
#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>
#include "types.h"
#include "oslib/oslib.h"
#include <vector>
#include <string>

int darw_printf(const char* text,...)
{
    va_list args;

    char temp[2048];
    va_start(args, text);
    vsnprintf(temp, sizeof(temp), text, args);
    va_end(args);

    NSLog(@"%s", temp);

    return 0;
}

void os_DoEvents() {
}

bool os_OpenWebUrl(const std::string& url)
{
	NSURL *target = [NSURL URLWithString:[NSString stringWithUTF8String:url.c_str()]];
	if (![[target scheme] isEqualToString:@"https"])
		return false;
	dispatch_async(dispatch_get_main_queue(), ^{
		[[UIApplication sharedApplication] openURL:target options:@{} completionHandler:^(BOOL opened) {
			if (!opened)
				os_notify("Could not open the browser");
		}];
	});
	return true;
}

bool os_CopyText(const std::string& text)
{
	NSString *value = [NSString stringWithUTF8String:text.c_str()];
	if (value == nil)
		return false;
	void (^copy)(void) = ^{ [UIPasteboard generalPasteboard].string = value; };
	if ([NSThread isMainThread])
		copy();
	else
		// Keep the copy ordered before the browser launch without blocking the render thread.
		dispatch_async(dispatch_get_main_queue(), copy);
	return true;
}

std::string os_PrecomposedString(std::string string){
    return [[[NSString stringWithUTF8String:string.c_str()] precomposedStringWithCanonicalMapping] UTF8String];
}

namespace hostfs
{

void saveScreenshot(const std::string& name, const std::vector<u8>& data)
{
	NSData* imageData = [NSData dataWithBytes:&data[0] length:data.size()];
	UIImage* pngImage = [UIImage imageWithData:imageData];
	UIImageWriteToSavedPhotosAlbum(pngImage, nil, nil, nil);
}

}
