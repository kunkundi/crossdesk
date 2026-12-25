set_project("crossdesk_harmony")
set_xmakever("3.1.1")
set_languages("c++17")
add_rules("mode.release", "mode.debug")
set_policy("package.precompiled", false)
add_cxflags("-fPIC")
includes("../../../deps/submodules/minirtc")
add_requires("openssl3 3.3.2", {system = false, configs = {shared = false}})

option("harmony_desktop_network")
    set_default(false)
option_end()
if has_config("harmony_desktop_network") then
    -- The upstream xmake package does not select an installer for the Harmony HDK.
    package("crossdesk-harmony-curl")
        set_homepage("https://curl.se/")
        set_license("curl")
        set_urls("https://curl.se/download/curl-$(version).tar.bz2")
        add_versions("8.21.0", "ad6f2f94934b38e31e48272833c99b891d045b4565fe942a53fbd27bd3910e16")
        add_deps("cmake", "openssl3 3.3.2")
        on_install("harmony", function (package)
            import("package.tools.cmake").install(package, {
                "-DBUILD_CURL_EXE=OFF", "-DBUILD_SHARED_LIBS=OFF", "-DBUILD_STATIC_LIBS=ON",
                "-DBUILD_TESTING=OFF", "-DBUILD_EXAMPLES=OFF", "-DBUILD_LIBCURL_DOCS=OFF",
                "-DBUILD_MISC_DOCS=OFF", "-DHTTP_ONLY=ON", "-DCURL_USE_OPENSSL=ON",
                "-DCURL_CA_PATH=/etc/security/certificates", "-DCURL_ZLIB=OFF",
                "-DCURL_BROTLI=OFF", "-DCURL_ZSTD=OFF", "-DUSE_NGHTTP2=OFF",
                "-DCURL_USE_LIBPSL=OFF", "-DCURL_USE_LIBIDN2=OFF", "-DCURL_USE_LIBSSH2=OFF"
            })
        end)
    package_end()
    add_requires("crossdesk-harmony-curl 8.21.0")
end

includes("../../../libs/controller/mobile_direct.lua")
target("crossdesk_harmony_mobile")
    add_mobile_direct_connection("../../..")
    set_kind("shared")
    set_default(false)
    add_deps("minirtc")
    add_packages("nlohmann_json", "libyuv", "openssl3")
    add_files("mobile_session.cpp", "media.cpp", "audio.cpp", "../../../libs/wire/src/remote_action.cpp", "../../../libs/wire/src/file_transfer.cpp", "../../../libs/wire/src/app_version.cpp")
    add_files("../../../libs/controller/src/mobile_device_trust.cpp")
    add_files("../../../libs/controller/src/mobile_game_layout.cpp", "../../../libs/controller/src/mobile_file_browser.cpp")
    add_files("../../../libs/controller/src/mobile_keyboard_mapping.cpp")
    add_files("../../../libs/controller/src/mobile_display_resolution.cpp")
    add_files("../../../apps/desktop/src/gui/runtime/cursor_image_decode.cpp", {defines = "CROSSDESK_MOBILE_CURSOR_DECODER"})
    -- Export only the bridge API; bundled static dependencies are internal.
    add_cxflags("-fvisibility=hidden", "-fvisibility-inlines-hidden")
    add_shflags("-Wl,--exclude-libs,ALL", {force = true})
    set_targetdir("../.native/mobile-libs/arm64-v8a")
    set_filename("libcrossdesk_harmony_core.so")
    add_includedirs("../../../deps/submodules/minirtc/src/api", "../../../libs/wire/include")
    add_includedirs("../../desktop/src/platform/common/input")
    add_includedirs("../../../libs/controller/include")
    add_shflags("-Wl,--no-undefined", {force = true})
    -- CMake imports this file by absolute path. An ELF SONAME keeps that build
    -- machine path out of libcrossdesk.so's runtime DT_NEEDED entries.
    add_shflags("-Wl,-soname,libcrossdesk_harmony_core.so", {force = true})
    add_syslinks("EGL", "GLESv3", "native_window", "ohaudio", "native_media_core", "hilog_ndk.z")
target_end()

-- Opt-in integration fixture: synthetic NV12/PCM only, without screen capture/input APIs.
target("crossdesk_harmony_mobile_fixture")
    set_default(false)
    set_kind("binary")
    add_deps("minirtc")
    add_packages("nlohmann_json", "spdlog")
    add_files("../tests/mobile_synthetic_host.cpp", "../../../libs/wire/src/remote_action.cpp", "../../../libs/wire/src/file_transfer.cpp")
    add_includedirs("../../../deps/submodules/minirtc/src/api", "../../../libs/wire/include", "../../../libs/controller/include")
    set_targetdir("../.native")
