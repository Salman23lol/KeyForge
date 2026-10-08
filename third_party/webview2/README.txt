Microsoft Edge WebView2 SDK, from the NuGet package Microsoft.Web.WebView2 1.0.4258.31
https://www.nuget.org/packages/Microsoft.Web.WebView2

Used under the BSD-style licence in 'LICENSE.txt' (Copyright (C) Microsoft Corporation).
Only what the build needs is kept, taken from the package's build/native folder:
WebView2.h and WebView2EnvironmentOptions.h (include), and the x64 WebView2LoaderStatic.lib,
which is linked into KeyForge.exe so that no WebView2Loader.dll has to ship.

This is the SDK only. The browser itself is the WebView2 Evergreen runtime, which is part of
Windows 11 and of current Windows 10; without it KeyForge uses its classic window.
