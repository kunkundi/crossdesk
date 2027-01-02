function setup_targets()
    local crossdesk_version = get_config("CROSSDESK_VERSION") or "0.0.0"
    local version_define = "CROSSDESK_VERSION=\"" .. crossdesk_version .. "\""
    local windows_resource_defines = {
        "CROSSDESK_VERSION_STRING=\"" .. crossdesk_version .. "\""
    }
    local version_base = crossdesk_version:gsub("^v", ""):match("^(%d[%d%.]*)") or "0.0.0"
    local version_parts = {}
    for part in version_base:gmatch("%d+") do
        local value = tonumber(part) or 0
        table.insert(version_parts, value <= 65535 and value or 0)
        if #version_parts == 4 then
            break
        end
    end
    while #version_parts < 4 do
        table.insert(version_parts, 0)
    end
    table.insert(windows_resource_defines,
        "CROSSDESK_VERSION_NUMERIC=" .. table.concat(version_parts, ","))

    local function copy_slint_runtime(target)
        local slint = target:pkg("slint")
        if not slint and target:dep("gui") then
            slint = target:dep("gui"):pkg("slint")
        end
        assert(slint, "the Slint package is required to copy its runtime")
        local runtime_dir = path.join(slint:installdir(), "lib")
        if target:is_plat("linux", "macosx") then
            -- Same-version Slint builds can contain different platform fixes.
            local library = target:is_plat("macosx") and "libslint_cpp.dylib" or "libslint_cpp.so"
            local runtime = path.join(runtime_dir, library)
            assert(os.isfile(runtime), "Slint runtime not found: " .. runtime)
            -- Replace atomically for concurrent linkers and macOS code signing.
            os.mkdir(target:targetdir())
            local staged = path.join(target:targetdir(), path.filename(os.tmpfile()))
            os.cp(runtime, staged)
            os.mv(staged, path.join(target:targetdir(), library))
            return
        end
        local runtime_dll = path.join(runtime_dir, "slint_cpp.dll")
        assert(os.isfile(runtime_dll), "Slint runtime not found: " .. runtime_dll)
        import("utils.binary.deplibs")
        local dependencies = deplibs(runtime_dll, {plat = "windows", arch = target:arch()})
        assert(dependencies and #dependencies > 0, "Cannot inspect Slint runtime dependencies: " .. runtime_dll)
        for _, dependency in ipairs(dependencies) do
            local name = path.filename(dependency):lower()
            assert(not (name:match("^vcruntime%d.*%.dll$") or name:match("^msvcp%d.*%.dll$") or
                name:match("^msvcr%d.*%.dll$") or name:match("^concrt%d.*%.dll$")),
                "Slint runtime depends on " .. dependency .. "; rebuild the Slint package with static CRT")
        end
        os.cp(runtime_dll, target:targetdir())
    end

    rule("crossdesk.slint_runtime")
        if is_plat("linux", "macosx") then
            -- The linker may search the output directory before the package.
            -- Stage the selected runtime before it can resolve an older copy.
            before_link(copy_slint_runtime)
        elseif is_plat("windows") then
            after_build(copy_slint_runtime)
        end
    rule_end()

    -- Both Windows distributions carry the display driver and the original
    -- VB-Audio ZIP next to CrossDesk.exe for offline, on-demand installation.
    local function copy_windows_driver_packages(target)
        if not target:is_plat("windows") then
            return
        end
        local source = path.join(os.projectdir(), "apps/desktop/resources/windows/vdd")
        for _, package_dir in ipairs({"x64", "ARM64", "win10/x64", "win10/ARM64"}) do
            for _, file in ipairs({"MttVDD.inf", "MttVDD.cat", "MttVDD.dll"}) do
                local driver = path.join(source, package_dir, file)
                assert(os.isfile(driver), "Missing Virtual Display Driver file: " .. driver)
            end
        end
        local destination = path.join(target:targetdir(), "vdd")
        os.tryrm(destination)
        os.cp(source, destination)
        os.cp(path.join(os.projectdir(), "apps/desktop/resources/windows/VBCABLE_Driver_Pack46.zip"), target:targetdir())
    end

    local crossdesk_windows_resource = "apps/desktop/resources/windows/crossdesk.rc"
    if is_config("CROSSDESK_PORTABLE", true) then
        crossdesk_windows_resource = "apps/desktop/resources/windows/crossdesk_portable.rc"
    end

    target("rd_log")
        set_kind("object")
        add_rules("crossdesk.build_identity")
        add_packages("spdlog", {public = true})
        add_files("apps/desktop/src/log/rd_log.cpp")
        add_includedirs("apps/desktop/src/common")
        add_includedirs("apps/desktop/src/log", {public = true})

    -- MiniRTC owns a target named "common". Reusing it merges the two targets
    -- and makes the media library inherit desktop sources and dependencies.
    target("private_file")
        set_kind("static")
        add_files("apps/desktop/src/common/private_file.cpp")
        add_includedirs("apps/desktop/src/common", {public = true})
        add_packages("openssl3", {public = true})
        if is_os("windows") then
            add_syslinks("Advapi32", {public = true})
        end

    target("desktop_credentials")
        set_kind("static")
        add_packages("openssl3", {public = true})
        add_includedirs("apps/desktop/src/common", {public = true})
        add_files("apps/desktop/src/common/credential_store.cpp")
        if is_os("macosx") then
            add_files("apps/desktop/src/platform/macos/credential_store.mm", {mxxflags = "-fobjc-arc"})
            add_frameworks("Foundation", "Security", {public = true})
        elseif is_os("windows") then
            add_deps("rd_log")
            add_syslinks("Advapi32", {public = true})
        elseif is_os("linux") then
            add_syslinks("dl", {public = true})
        end

    target("desktop_common")
        set_kind("object")
        add_deps("rd_log", "crossdesk_wire")
        add_packages("libyuv", "openssl3")
        add_packages("concurrentqueue")
        add_files("apps/desktop/src/common/*.cpp")
        remove_files("apps/desktop/src/common/private_file.cpp")
        remove_files("apps/desktop/src/common/credential_store.cpp")
        add_deps("private_file", "desktop_credentials")
        if is_os("windows") then
            add_files("apps/desktop/src/platform/windows/system_info.cpp",
                "apps/desktop/src/platform/windows/screen_lock.cpp",
                "apps/desktop/src/platform/windows/desktop_automation.cpp",
                "apps/desktop/src/platform/windows/drop_directory.cpp")
            add_syslinks("Advapi32", "Wtsapi32", "Ole32", "OleAut32", "Uiautomationcore", "Shell32", "Shcore", "Uuid",
                "PowrProf", {public = true})
        elseif is_os("macosx") then
            add_files("apps/desktop/src/platform/macos/system_info.cpp",
                "apps/desktop/src/platform/macos/screen_lock.cpp",
                "apps/desktop/src/platform/macos/desktop_automation.mm")
            add_files("apps/desktop/src/platform/macos/drop_directory.mm", {mxxflags = "-fobjc-arc"})
            add_frameworks("AppKit", "ApplicationServices", "Security", "CoreFoundation", {public = true})
        elseif is_os("linux") then
            add_files("apps/desktop/src/platform/linux/system_info.cpp",
                "apps/desktop/src/platform/linux/screen_lock.cpp",
                "apps/desktop/src/platform/linux/desktop_automation.cpp",
                "apps/desktop/src/platform/linux/common/*.cpp")
            add_includedirs("apps/desktop/src/platform/linux/common")
            add_syslinks("Xi", "xcb", "dl", {public = true})
            -- libatspi uses the system GLib. Importing its pkg-config GLib link
            -- would move MiniRTC's static GLib after its iconv and PCRE2 dependencies.
            add_packages("atspi", {public = true, links = "atspi"})
            on_load(function (target)
                if target:pkg("atspi") then target:add("defines", "CROSSDESK_HAS_ATSPI=1") end
            end)
        end
        add_includedirs("apps/desktop/src/common", {public = true})

    target("path_manager_portable_test")
        set_kind("binary")
        set_default(false)
        set_policy("build.ccache", false)
        add_defines("CROSSDESK_PORTABLE=1")
        add_includedirs("apps/desktop/src", "apps/desktop/src/path_manager")
        add_files("apps/desktop/tests/path_manager_portable_test.cpp",
            "apps/desktop/src/path_manager/path_manager.cpp")
        if is_os("windows") then
            add_files("apps/desktop/src/platform/windows/path_backend.cpp")
            add_syslinks("Shell32", "Ole32")
        elseif is_os("macosx") then
            add_files("apps/desktop/src/platform/macos/path_backend.cpp")
        elseif is_os("linux") then
            add_files("apps/desktop/src/platform/linux/path_backend.cpp")
        end

    target("macos_keyboard_modifier_state_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src/platform/macos/input")
        add_files("apps/desktop/tests/macos_keyboard_modifier_state_test.cpp")

    if is_os("macosx") then
        target("macos_keyboard_capturer_test")
            set_kind("binary")
            set_default(false)
            add_includedirs("apps/desktop/src/platform/macos/input",
                "apps/desktop/src/platform/common/input",
                "apps/desktop/src/device_controller", "apps/desktop/src/common",
                "apps/desktop/src/log", "libs/wire/include")
            add_files("apps/desktop/tests/macos_keyboard_capturer_test.cpp",
                "apps/desktop/src/platform/macos/input/keyboard/extended_keys.mm")
            add_frameworks("AppKit", "ApplicationServices", "Carbon", "IOKit")
    end

    target("cursor_position_test")
        set_kind("binary")
        set_default(false)
        add_deps("crossdesk_wire")
        add_includedirs("apps/desktop/src/common", "apps/desktop/src/gui",
            "apps/desktop/src/gui/runtime")
        add_files("apps/desktop/tests/cursor_position_test.cpp")

    target("display_drag_test")
        set_kind("binary")
        set_default(false)
        set_languages("c++20")
        add_deps("crossdesk_wire")
        add_includedirs("apps/desktop/src/gui")
        add_files("apps/desktop/tests/display_drag_test.cpp",
            "apps/desktop/src/gui/features/input/remote_input_dispatcher.cpp")

    target("single_instance")
        set_kind("object")
        add_includedirs("apps/desktop/src", {public = true})
        if is_os("windows") then
            add_files("apps/desktop/src/platform/windows/single_instance.cpp")
            add_files("apps/desktop/src/platform/windows/gui/instance_activation.cpp")
            add_syslinks("Advapi32", "User32")
        else
            add_files("apps/desktop/src/platform/common/posix_single_instance.cpp")
            add_files("apps/desktop/src/platform/common/posix_instance_activation.cpp")
        end

    target("recent_shortcut_test")
        set_kind("binary")
        set_default(false)
        add_packages("libyuv", "openssl3", "nlohmann_json")
        add_deps("rd_log", "crossdesk_wire", "private_file", "minirtc")
        add_defines("CROSSDESK_LAN_CONTROLLER_ONLY")
        add_includedirs("apps/desktop/src", "apps/desktop/src/thumbnail",
            "deps/submodules/minirtc/src/api")
        add_files("apps/desktop/tests/recent_shortcut_test.cpp",
            "apps/desktop/src/thumbnail/thumbnail.cpp",
            "apps/desktop/src/common/windows_unlock_credentials.cpp",
            "apps/desktop/src/network/lan/lan_identity.cpp",
            "apps/desktop/src/network/lan/lan_password.cpp")
        if is_os("windows") then
            add_syslinks("Iphlpapi", "Ws2_32")
        end

    target("repository_structure_test")
        set_kind("binary")
        set_default(false)
        add_files("apps/desktop/tests/repository_structure_test.cpp")

    target("connection_status_protocol_test")
        set_kind("binary")
        set_default(false)
        add_files("apps/desktop/tests/connection_status_protocol_test.cpp")

    target("disconnect_lock_policy_test")
        set_kind("binary")
        set_default(false)
        set_languages("c++20")
        add_includedirs("apps/desktop/src/gui")
        add_files("apps/desktop/tests/disconnect_lock_policy_test.cpp")

    target("video_callback_lifetime_test")
        set_kind("binary")
        set_default(false)
        add_files("apps/desktop/tests/video_callback_lifetime_test.cpp")

    target("windows_manifest_resource_test")
        set_kind("binary")
        set_default(false)
        add_files("apps/desktop/tests/windows_manifest_resource_test.cpp")

    target("windows_service_mouse_ipc_test")
        set_kind("binary")
        set_default(false)
        add_files("apps/desktop/tests/windows_service_mouse_ipc_test.cpp")

    target("windows_unattended_policy_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src")
        add_files("apps/desktop/tests/windows_unattended_policy_test.cpp")

    target("windows_mouse_controller_safety_test")
        set_kind("binary")
        set_default(false)
        add_files("apps/desktop/tests/windows_mouse_controller_safety_test.cpp")

    if is_os("windows") then
        target("windows_desktop_shortcut_test")
            set_kind("binary")
            set_default(false)
            add_includedirs("apps/desktop/src")
            add_files("apps/desktop/tests/windows_desktop_shortcut_test.cpp",
                "apps/desktop/src/platform/windows/gui/desktop_shortcut.cpp")
            add_syslinks("Shell32", "Ole32", "Uuid", "Shlwapi")

        target("windows_shortcut_activation_test")
            set_kind("binary")
            set_default(false)
            add_deps("single_instance")
            add_files("apps/desktop/tests/windows_shortcut_activation_test.cpp")
            add_syslinks("Advapi32", "User32")

        target("windows_keyboard_capturer_test")
            set_kind("binary")
            set_default(false)
            add_includedirs("apps/desktop/src/platform/windows/input",
                "apps/desktop/src/platform/common/input",
                "apps/desktop/src/device_controller", "apps/desktop/src/common",
                "apps/desktop/src/log", "libs/wire/include")
            add_files("apps/desktop/tests/windows_keyboard_capturer_test.cpp")
            add_syslinks("user32")
    end

    if is_os("macosx") then
        target("macos_keyboard_tap_state_test")
            set_kind("binary")
            set_default(false)
            add_includedirs("apps/desktop/src/platform/macos/input",
                "apps/desktop/src/platform/common/input",
                "apps/desktop/src/device_controller", "apps/desktop/src/common",
                "apps/desktop/src/log", "libs/wire/include")
            add_files("apps/desktop/tests/macos_keyboard_tap_state_test.cpp",
                "apps/desktop/src/platform/macos/input/keyboard/extended_keys.mm")
            add_frameworks("AppKit", "ApplicationServices", "Carbon", "IOKit")
    end

    target("windows_sas_guard_test")
        set_kind("binary")
        set_default(false)
        add_includedirs("apps/desktop/src/platform/windows/service")
        add_files("apps/desktop/tests/windows_sas_guard_test.cpp")

    target("crossdesk_ui")
        set_kind("static")
        set_languages("c++20")
        -- Generated bindings are not the video/rendering hot path. Optimizing
        -- them for size avoids expensive inlining of the large UI object tree.
        if is_mode("release") then
            set_optimize("smallest")
        end
        add_packages("slint", {public = true})
        add_rules("slint")
        add_files("apps/desktop/src/gui/ui/crossdesk_ui.slint")
        if is_os("windows") then
            add_cxxflags("/bigobj")
        end

    target("slint_ui_smoke_test")
        set_kind("binary")
        set_languages("c++20")
        set_default(false)
        if is_os("windows") then
            add_cxxflags("/bigobj")
        end
        add_packages("slint")
        add_deps("crossdesk_ui")
        add_includedirs("apps/desktop/src/gui", "apps/desktop/src/gui/assets/fonts",
            "apps/desktop/src/gui/assets/localization")
        add_files("apps/desktop/tests/slint_ui_smoke_test.cpp")
        add_rules("crossdesk.slint_runtime")

    if is_os("linux") then
        target("linux_unicode_hex_input_test")
            set_kind("binary")
            set_languages("c++17")
            set_default(false)
            add_includedirs("apps/desktop/src/platform/linux/input", "libs/wire/include")
            add_files("apps/desktop/tests/linux_unicode_hex_input_test.cpp")

        target("linux_x11_capture_recovery_test")
            set_kind("binary")
            set_default(false)
            add_packages("libyuv")
            add_includedirs("apps/desktop/src/common", "apps/desktop/src/log",
                "apps/desktop/src/screen_capturer", "apps/desktop/src/device_controller",
                "apps/desktop/src/platform/linux/common", "libs/wire/include",
                "deps/submodules/minirtc/src/api")
            add_syslinks("X11", "Xext", "Xrandr", "Xfixes", "Xtst", "pthread")
            add_files("apps/desktop/tests/linux_x11_capture_recovery_test.cpp")

        if is_config("USE_WAYLAND", true) then
            target("linux_wayland_preauthorization_test")
                set_kind("binary")
                set_default(false)
                add_deps("rd_log")
                add_includedirs("apps/desktop/src/common", "apps/desktop/src/screen_capturer",
                    "apps/desktop/src/platform/linux/common", "apps/desktop/src/platform/linux/screen_capturer",
                    "libs/wire/include", "deps/submodules/minirtc/src/api")
                add_files("apps/desktop/tests/linux_wayland_preauthorization_test.cpp",
                    "apps/desktop/src/platform/linux/screen_capturer/screen_capturer_wayland.cpp",
                    "apps/desktop/src/common/shared_cursor_state.cpp")
        end
    end

    if is_os("linux") and is_arch("x86_64") and is_config("USE_CUDA", true) then
        target("linux_cuda_graphics_test")
            set_kind("binary")
            set_default(false)
            add_packages("spdlog")
            add_includedirs("apps/desktop/src", "apps/desktop/src/log",
                "deps/submodules/minirtc/src/api")
            add_files("apps/desktop/tests/linux_cuda_graphics_test.cpp",
                "apps/desktop/src/platform/linux/gui/cuda_graphics.cpp")
    end

    target("slint_stream_render_test")
        set_kind("binary")
        set_languages("c++20")
        set_default(false)
        if is_os("windows") then
            add_cxxflags("/bigobj")
        end
        add_packages("slint")
        add_deps("crossdesk_ui")
        add_includedirs("apps/desktop/src/gui")
        add_files("apps/desktop/tests/slint_stream_render_test.cpp")
        add_rules("crossdesk.slint_runtime")

    target("slint_popup_render_test")
        set_kind("binary")
        set_languages("c++20")
        set_default(false)
        if is_os("windows") then
            add_cxxflags("/bigobj")
        end
        add_packages("slint")
        add_deps("crossdesk_ui")
        add_includedirs("apps/desktop/src/gui", "apps/desktop/src/gui/assets/localization")
        add_files("apps/desktop/tests/slint_popup_render_test.cpp")
        add_rules("crossdesk.slint_runtime")

    target("version_checker_test")
        set_kind("binary")
        set_default(false)
        add_deps("version_checker")
        add_files("apps/desktop/tests/version_checker_test.cpp")

    target("update_checker_test")
        set_kind("binary")
        set_default(false)
        add_deps("version_checker")
        add_files("apps/desktop/tests/update_checker_test.cpp")

    target("privacy")
        set_kind("object")
        add_deps("rd_log", "crossdesk_wire")
        add_files("apps/desktop/src/privacy/privacy_controller.cpp")
        add_includedirs("apps/desktop/src/privacy", {public = true})
        if is_os("windows") then
            add_files("apps/desktop/src/platform/windows/privacy/*.cpp")
            add_deps("crossdesk_privacy_cursor_helper")
            add_deps("crossdesk_privacy_window", {inherit = false})
            add_includedirs("apps/desktop/src/platform/windows/input")
            add_syslinks("Wtsapi32", "Ole32", {public = true})
        elseif is_os("macosx") then
            add_files("apps/desktop/src/platform/macos/privacy/*.mm")
            add_mxxflags("-fobjc-arc")
            add_frameworks("AppKit", "ApplicationServices", {public = true})
        elseif is_os("linux") then
            add_files("apps/desktop/src/platform/linux/privacy/*.cpp")
            add_syslinks("Xi", {public = true})
        end

    if is_os("windows") then
        target("windows_virtual_display")
            set_kind("object")
            add_deps("rd_log")
            add_includedirs("apps/desktop/src/common", "libs/wire/include")
            add_files("apps/desktop/src/platform/windows/virtual_display/vdd_display.cpp",
                "apps/desktop/src/platform/windows/virtual_display/vdd_broker.cpp",
                "apps/desktop/src/platform/windows/virtual_display/vdd_driver.cpp")
            add_syslinks("User32", "Gdi32", "Advapi32", "Shell32", "Setupapi", "Swdevice", "Cfgmgr32", "Bcrypt",
                {public = true})

        target("crossdesk_privacy_window")
            set_kind("shared")
            set_runtimes("MT")
            add_files("apps/desktop/src/platform/windows/privacy/band_module/main.cpp")
            add_files("apps/desktop/src/platform/windows/privacy/band_module/privacy_cover_renderer.cpp")
            add_files("apps/desktop/resources/windows/crossdesk_privacy_window.rc",
                {defines = windows_resource_defines})
            add_syslinks("user32", "gdi32", "dwmapi")

        target("crossdesk_privacy_cursor_helper")
            set_kind("binary")
            add_files("apps/desktop/src/platform/windows/privacy/cursor_helper/main.cpp")
    end

    target("screen_capturer")
        set_kind("object")
        add_deps("rd_log", "desktop_common", "crossdesk_wire")
        add_includedirs("apps/desktop/src/screen_capturer", {public = true})
        add_includedirs("deps/submodules/minirtc/src/api", {public = true})
        add_includedirs("deps/submodules/minirtc/src/shared")
        if is_os("windows") then
            add_deps("privacy", "windows_hdr_capture")
            add_packages("libyuv", "nlohmann_json")
            add_files("apps/desktop/src/screen_capturer/captured_nv12_frame.cpp")
            add_files("apps/desktop/src/platform/windows/screen_capturer/screen_capturer_dxgi.cpp",
                "apps/desktop/src/platform/windows/screen_capturer/dxgi_nv12_frames.cpp",
                "apps/desktop/src/platform/windows/screen_capturer/screen_capturer_gdi.cpp",
                "apps/desktop/src/platform/windows/screen_capturer/screen_capturer_win.cpp",
                "apps/desktop/src/platform/windows/screen_capturer/screen_capturer_factory.cpp")
            add_deps("windows_virtual_display")
            add_files("apps/desktop/src/platform/windows/virtual_display/virtual_display_provisioner.cpp")
            add_includedirs("apps/desktop/src/platform/windows",
                "apps/desktop/src/platform/windows/screen_capturer",
                "apps/desktop/src/platform/windows/service",
                "apps/desktop/src/platform/windows/virtual_display")
            add_syslinks("RuntimeObject", "PowrProf", {public = true})
        elseif is_os("macosx") then
            add_deps("privacy")
            add_mxxflags("-fobjc-arc")
            add_files("apps/desktop/src/platform/macos/screen_capturer/*.cpp",
                "apps/desktop/src/platform/macos/screen_capturer/*.mm",
                "apps/desktop/src/platform/macos/virtual_display/*.mm")
            add_includedirs("apps/desktop/src/platform/macos/screen_capturer",
                "deps/submodules/minirtc/src/media/resolution_adapter")
        elseif is_os("linux") then
            add_deps("privacy")
            add_packages("libyuv")
            add_files("apps/desktop/src/platform/linux/screen_capturer/screen_capturer_linux.cpp")
            add_files("apps/desktop/src/platform/linux/screen_capturer/screen_capturer_x11.cpp")
            add_files("apps/desktop/src/platform/linux/screen_capturer/display_resolution_linux.cpp",
                "apps/desktop/src/platform/linux/screen_capturer/display_scale_linux.cpp")
            add_files("apps/desktop/src/platform/linux/virtual_display/*.cpp")
            add_syslinks("systemd", {public = true})
            add_files("apps/desktop/src/platform/linux/screen_capturer/screen_capturer_drm.cpp")
            add_files("apps/desktop/src/platform/linux/screen_capturer/screen_capturer_factory.cpp")
            if is_config("USE_WAYLAND", true) then
                add_files("apps/desktop/src/platform/linux/screen_capturer/screen_capturer_wayland.cpp")
                add_files("apps/desktop/src/platform/linux/screen_capturer/screen_capturer_wayland_portal.cpp")
                add_files("apps/desktop/src/platform/linux/screen_capturer/screen_capturer_wayland_pipewire.cpp")
            end
            add_includedirs("apps/desktop/src/platform/linux/screen_capturer",
                "apps/desktop/src/platform/linux/common")
        end

    if is_os("linux") then
        target("headless_console")
            set_kind("object")
            add_deps("rd_log", "config_center", "assets")
            add_includedirs("apps/desktop/src", {public = true})
            add_files("apps/desktop/src/platform/linux/headless/headless_console.cpp",
                "apps/desktop/src/platform/linux/headless/headless_settings.cpp")
        target_end()

    end

    target("speaker_capturer")
        set_kind("object")
        add_deps("rd_log", "crossdesk_wire")
        add_includedirs("apps/desktop/src/speaker_capturer", {public = true})
        add_files("apps/desktop/src/speaker_capturer/speaker_capture_controller.cpp")
        if is_os("windows") then
            add_packages("miniaudio")
            add_syslinks("Mmdevapi", "user32", {public = true})
            add_files("apps/desktop/src/platform/windows/speaker_capturer/*.cpp")
            add_includedirs("apps/desktop/src/platform/windows/speaker_capturer")
        elseif is_os("macosx") then
            add_packages("libsdl3")
            add_files("apps/desktop/src/platform/macos/speaker_capturer/*.cpp")
            add_files("apps/desktop/src/platform/macos/speaker_capturer/*.mm",
                {mxxflags = "-fobjc-arc"})
            add_includedirs("apps/desktop/src/platform/macos/speaker_capturer")
        elseif is_os("linux") then
            add_files("apps/desktop/src/platform/linux/speaker_capturer/*.cpp")
            add_includedirs("apps/desktop/src/platform/linux/speaker_capturer")
        end

    target("device_controller")
        set_kind("object")
        add_deps("rd_log", "desktop_common", "crossdesk_wire")
        add_includedirs("apps/desktop/src/device_controller", {public = true})
        add_includedirs("apps/desktop/src/platform/common/input")
        if is_os("windows") then
            add_deps("windows_unattended_config")
            add_files("apps/desktop/src/platform/windows/input/mouse/*.cpp",
                "apps/desktop/src/platform/windows/input/keyboard/*.cpp",
                "apps/desktop/src/platform/windows/input/windows_input_injector.cpp",
                "apps/desktop/src/platform/windows/input/device_controller_factory.cpp")
            add_includedirs("apps/desktop/src/platform/windows",
                "apps/desktop/src/platform/windows/service",
                "apps/desktop/src/platform/windows/input/mouse",
                "apps/desktop/src/platform/windows/input/keyboard",
                "apps/desktop/src/platform/windows/input")
            add_syslinks("Wtsapi32", "oleacc", "oleaut32", "ole32", {public = true})
        elseif is_os("macosx") then
            add_frameworks("AppKit", "Carbon", {public = true})
            add_files("apps/desktop/src/platform/macos/input/mouse/*.cpp",
                "apps/desktop/src/platform/macos/input/keyboard/*.cpp",
                "apps/desktop/src/platform/macos/input/keyboard/extended_keys.mm",
                "apps/desktop/src/platform/macos/input/device_controller_factory.cpp")
            add_includedirs("apps/desktop/src/platform/macos/input/mouse",
                "apps/desktop/src/platform/macos/input/keyboard",
                "apps/desktop/src/platform/macos/input")
        elseif is_os("linux") then
            add_files("apps/desktop/src/platform/linux/input/mouse/*.cpp",
                "apps/desktop/src/platform/linux/input/keyboard/*.cpp",
                "apps/desktop/src/platform/linux/input/device_controller_factory.cpp")
            add_syslinks("Xi", "xkbcommon", {public = true})
            add_includedirs("apps/desktop/src/platform/linux/input/mouse",
                "apps/desktop/src/platform/linux/input/keyboard",
                "apps/desktop/src/platform/linux/input",
                "apps/desktop/src/platform/linux/common")
        end

    target("thumbnail")
        set_kind("object")
        add_packages("libyuv", "openssl3", "nlohmann_json")
        add_deps("rd_log", "desktop_common")
        add_files("apps/desktop/src/thumbnail/*.cpp")
        add_includedirs("apps/desktop/src/thumbnail", {public = true})

    target("autostart")
        set_kind("object")
        add_deps("rd_log")
        add_files("apps/desktop/src/autostart/*.cpp")
        if is_os("windows") then
            if is_config("CROSSDESK_PORTABLE", true) then
                add_defines("CROSSDESK_PORTABLE=1")
            end
            add_files("apps/desktop/src/platform/windows/autostart.cpp")
            add_syslinks("Advapi32", "Ole32", "OleAut32", "Taskschd", {public = true})
        elseif is_os("macosx") then
            add_files("apps/desktop/src/platform/macos/autostart.mm")
            add_frameworks("Foundation", {public = true})
        elseif is_os("linux") then
            add_files("apps/desktop/src/platform/linux/autostart.cpp")
        end
        add_includedirs("apps/desktop/src")
        add_includedirs("apps/desktop/src/autostart", {public = true})

    if is_os("windows") then
        target("windows_unattended_config")
            set_kind("object")
            add_deps("private_file", "rd_log")
            add_packages("nlohmann_json")
            add_files("apps/desktop/src/platform/windows/service/unattended_security.cpp")
            add_files("apps/desktop/src/platform/windows/service/unattended_config.cpp",
                {defines = version_define})
            add_files("apps/desktop/src/platform/windows/service/shared_identity.cpp")
            add_includedirs("apps/desktop/src")
            add_includedirs("apps/desktop/src/platform/windows/service")
            add_syslinks("Advapi32", "Shell32", "Ole32", "Ntdll", {public = true})

        target("windows_unattended_security_test")
            set_kind("binary")
            set_default(false)
            add_deps("windows_unattended_config")
            add_includedirs("apps/desktop/src/platform/windows/service")
            add_files("apps/desktop/tests/windows_unattended_security_test.cpp")

        target("windows_service_lifetime_test")
            set_kind("binary")
            set_default(false)
            add_includedirs("apps/desktop/src/platform/windows/service")
            add_files("apps/desktop/tests/windows_service_lifetime_test.cpp")

        target("windows_autostart_test")
            set_kind("binary")
            set_default(false)
            add_deps("autostart", "rd_log")
            add_includedirs("apps/desktop/src")
            if is_config("CROSSDESK_PORTABLE", true) then
                add_defines("CROSSDESK_PORTABLE=1")
            end
            add_files("apps/desktop/tests/windows_autostart_test.cpp")

        target("windows_runtime_daemon")
            set_kind("static")
            add_includedirs("apps/desktop/src", {public = true})
            add_files("apps/desktop/src/platform/windows/runtime_daemon.cpp")
            add_syslinks("User32", "Shell32", {public = true})
    end

    target("config_center")
        local proxy_port = tonumber(get_config("CROSSDESK_PUBLIC_PROXY_WSS_PORT") or "9099")
        if not proxy_port or proxy_port % 1 ~= 0 or proxy_port < 1 or proxy_port > 65535 then
            raise("CROSSDESK_PUBLIC_PROXY_WSS_PORT must be in 1..65535")
        end
        add_defines("CROSSDESK_PUBLIC_PROXY_WSS_PORT=" .. tostring(proxy_port))
        set_kind("object")
        add_packages("nlohmann_json")
        add_deps("rd_log", "autostart", "private_file", "desktop_credentials")
        if is_os("macosx") then add_frameworks("SystemConfiguration", {public = true}) end
        if is_os("windows") then add_syslinks("winhttp", "crypt32", {public = true}) end
        if is_os("linux") then
            add_deps("linux_runtime_daemon")
        elseif is_os("windows") then
            add_deps("windows_runtime_daemon")
        elseif is_os("macosx") then
            add_deps("macos_runtime_daemon")
        end
        add_files("apps/desktop/src/config_center/*.cpp")
        add_includedirs("apps/desktop/src", "apps/desktop/src/config_center",
            "libs/controller/include", "deps/submodules/minirtc/src/api",
            {public = true})

    if is_os("linux") then
        target("linux_runtime_daemon")
            set_kind("static")
            add_includedirs("apps/desktop/src", {public = true})
            add_files("apps/desktop/src/platform/linux/runtime_daemon.cpp")
            add_syslinks("dl", {public = true})
    end

    if is_os("macosx") then
        target("macos_runtime_daemon")
            set_kind("static")
            add_includedirs("apps/desktop/src", {public = true})
            add_files("apps/desktop/src/platform/macos/runtime_daemon.mm")
            add_mxxflags("-fobjc-arc")
            add_frameworks("AppKit", "CoreFoundation", {public = true})
    end

    target("assets")
        set_kind("headeronly")
        add_includedirs("apps/desktop/src/gui/assets/localization",
            "apps/desktop/src/gui/assets/fonts", {public = true})

    target("https_proxy")
        set_kind("static")
        add_files("apps/desktop/src/network/https_proxy.cpp")
        add_includedirs("apps/desktop/src", {public = true})
        if is_os("macosx") then
            add_syslinks("curl", {public = true})
        else
            add_packages("libcurl", {public = true})
        end

    target("updater_core")
        add_deps("https_proxy", "private_file")
        set_kind("static")
        add_packages("openssl3", "nlohmann_json")
        add_deps("crossdesk_wire")
        add_includedirs("apps/desktop/src", {public = true})
        local update_key = get_config("CROSSDESK_UPDATE_PUBLIC_KEY") or
            os.getenv("CROSSDESK_UPDATE_PUBLIC_KEY") or ""
        on_load(function ()
            assert(update_key == "" or (#update_key == 64 and update_key:match("^[0-9a-f]+$")),
                "CROSSDESK_UPDATE_PUBLIC_KEY must be a 32-byte lowercase hex Ed25519 public key")
        end)
        add_files("apps/desktop/src/updater/package_download.cpp")
        add_files("apps/desktop/src/updater/update_core.cpp",
            {defines = {version_define, "CROSSDESK_UPDATE_PUBLIC_KEY=\"" .. update_key .. "\""}})
        if is_os("windows") then
            add_files("apps/desktop/src/platform/windows/updater/*.cpp")
            add_syslinks("Advapi32", "Shell32", "Ole32", {public = true})
        else
            add_files("apps/desktop/src/platform/common/updater_posix.cpp")
            if is_os("macosx") then
                add_files("apps/desktop/src/platform/macos/updater/*.cpp")
                add_syslinks("proc", {public = true})
                add_frameworks("Security", "CoreFoundation", {public = true})
            else
                add_files("apps/desktop/src/platform/linux/updater/*.cpp")
            end
        end

    if not is_config("CROSSDESK_PORTABLE", true) then
        if is_os("windows") then
            -- Embedded in NSIS only. It must run while all installed binaries
            -- (including the installed updater) are being replaced.
            target("crossdesk_install_files")
                set_kind("binary")
                add_files("apps/desktop/src/platform/windows/installer/install_files.cpp")
                add_files("apps/desktop/resources/windows/crossdesk_install_files.rc",
                    {defines = windows_resource_defines})
                add_syslinks("Ole32")
        end

        target("crossdesk_updater")
            set_kind("binary")
            add_deps("updater_core", "single_instance")
            add_packages("nlohmann_json")
            add_files("apps/desktop/src/updater/main.cpp")
            if is_os("windows") then
                add_files("apps/desktop/resources/windows/crossdesk_updater.rc",
                    {defines = windows_resource_defines})
            end
    end

    target("version_checker")
        set_kind("object")
        add_packages("nlohmann_json", {public = true})
        add_deps("rd_log", "crossdesk_wire", "updater_core")
        if is_config("CROSSDESK_PORTABLE", true) then
            add_defines("CROSSDESK_PORTABLE=1")
        end
        add_files("apps/desktop/src/version_checker/*.cpp")
        add_includedirs("apps/desktop/src/version_checker", {public = true})

    target("tools")
        set_kind("object")
        add_deps("rd_log", "desktop_common", "crossdesk_wire")
        add_files("apps/desktop/src/tools/*.cpp")
        if is_os("windows") then
            add_files("apps/desktop/src/platform/windows/clipboard.cpp",
                "apps/desktop/src/platform/windows/clipboard_file_offer.cpp",
                "apps/desktop/src/platform/windows/clipboard_image.cpp")
            add_syslinks("ole32", "shlwapi", "uuid", "windowscodecs", "gdi32", {public = true})
        elseif is_os("macosx") then
            add_files("apps/desktop/src/platform/macos/clipboard.mm",
                "apps/desktop/src/platform/macos/clipboard_file_offer.mm")
            add_frameworks("CoreServices", "ImageIO", {public = true})
        elseif is_os("linux") then
            add_files("apps/desktop/src/platform/linux/clipboard.cpp",
                "apps/desktop/src/platform/linux/clipboard_file_offer.cpp",
                "apps/desktop/src/platform/linux/clipboard_fuse2_mount.cpp",
                "apps/desktop/src/platform/linux/clipboard_fuse3_mount.cpp")
            -- Only the FUSE headers are needed at build time. Load the runtime
            -- dynamically so either installed major version can be used.
            add_defines("_FILE_OFFSET_BITS=64")
            add_packages("libsdl3")
        end
        add_includedirs("apps/desktop/src", "apps/desktop/src/tools", {public = true})
        add_includedirs("libs/controller/include", {public = true})

    target("gui")
        set_kind("object")
        add_rules("crossdesk.about_resources")
        set_languages("c++20")
        -- spdlog 1.14 bundles fmt 10, whose consteval parser is rejected by
        -- current Apple Clang in C++20 mode. Keep the established dependency
        -- version and use fmt's supported runtime-parser fallback here.
        add_defines("FMT_CONSTEVAL=")
        add_packages("slint", {public = true})
        add_packages("libyuv", "tinyfiledialogs", "openssl3", "libsdl3", "nlohmann_json", "asio", "websocketpp")
        add_defines("ASIO_STANDALONE")
        add_files("apps/desktop/src/network/lan/*.cpp")
        if not is_config("CROSSDESK_PORTABLE", true) then
            add_defines("CROSSDESK_HAS_UPDATER=1", {public = true})
            add_deps("updater_core")
            add_files("apps/desktop/src/updater/update_controller.cpp")
        end
        if is_config("CROSSDESK_PORTABLE", true) then
            -- RuntimeState changes layout in portable builds. Consumers of GUI
            -- headers must see the same definition, without affecting its deps.
            add_defines("CROSSDESK_PORTABLE=1", {public = true})
        end
        add_deps("rd_log", "desktop_common", "assets", "config_center", "minirtc",
            "single_instance",
            "path_manager", "screen_capturer", "speaker_capturer",
            "device_controller", "thumbnail", "version_checker", "tools",
            "crossdesk_wire", "crossdesk_file_browser", "privacy", "crossdesk_ui")
        add_files("apps/desktop/src/gui/render.cpp", "apps/desktop/src/gui/application/gui_application.cpp",
            "apps/desktop/src/gui/rendering/*.cpp",
            "apps/desktop/src/gui/runtime/*.cpp",
            "apps/desktop/src/gui/features/about/*.cpp",
            "apps/desktop/src/gui/features/feedback/*.cpp",
            "apps/desktop/src/platform/common/gui/service_status_runtime.cpp",
            "apps/desktop/src/gui/features/devices/*.cpp", "apps/desktop/src/gui/features/input/*.cpp",
            "apps/desktop/src/gui/features/clipboard/*.cpp", "apps/desktop/src/gui/features/file_transfer/*.cpp",
            "apps/desktop/src/gui/features/settings/*.cpp", "apps/desktop/src/gui/features/gallery/*.cpp")
        -- Only these translation units consume the application version. Keep
        -- version changes out of the flags for media and the rest of the GUI.
        add_files("apps/desktop/src/gui/application/gui_application.cpp",
            "apps/desktop/src/gui/runtime/peer_event_handler.cpp",
            {defines = version_define})
        add_includedirs("apps/desktop/src", "apps/desktop/src/gui", {public = true})
        add_includedirs("apps/desktop/src/platform/common/input")
        if is_os("windows") or is_os("linux") then
            add_defines("CROSSDESK_HAS_DEVICE_CLI=1", {public = true})
            add_files("apps/desktop/src/gui/cli/device_cli.cpp",
                "apps/desktop/src/gui/cli/device_commands.cpp")
        end
        if is_os("windows") then
            add_cxxflags("/bigobj")
            add_deps("windows_unattended_config")
            add_files("apps/desktop/src/platform/windows/gui/application/unattended_application.cpp")
            add_files("apps/desktop/src/platform/windows/gui/application/host_endpoint.cpp",
                "apps/desktop/src/platform/windows/gui/application/device_cli.cpp",
                "apps/desktop/src/platform/windows/gui/application/id_session_router.cpp",
                "apps/desktop/src/platform/windows/gui/application/device_registration.cpp",
                "apps/desktop/src/platform/windows/gui/application/local_host_application.cpp",
                "apps/desktop/src/platform/windows/service/local_host_channel.cpp")
            add_files("apps/desktop/src/platform/windows/unlock/windows_unlock.cpp")
            add_syslinks("Credui", "Crypt32", "Cfgmgr32", {public = true})
            add_syslinks("Wtsapi32")
            add_links("opengl32")
            add_syslinks("Comctl32", "Iphlpapi", "Ws2_32", "Advapi32", {public = true})
            add_syslinks("Shlwapi", "Shell32", "Ole32", "Uuid", {public = true})
            add_files("apps/desktop/src/platform/windows/gui/tray/win_tray.cpp",
                "apps/desktop/src/platform/windows/gui/desktop_shortcut.cpp",
                "apps/desktop/src/platform/windows/gui/slint_backend.cpp",
                "apps/desktop/src/platform/windows/gui/d3d11_opengl_video.cpp",
                "apps/desktop/src/platform/windows/gui/folder_dialog.cpp",
                "apps/desktop/src/platform/windows/gui/window_icons.cpp",
                "apps/desktop/src/platform/windows/gui/window_fullscreen_shortcut.cpp",
                "apps/desktop/src/platform/windows/gui/window_taskbar.cpp",
                "apps/desktop/src/platform/windows/gui/stream_fullscreen.cpp",
                "apps/desktop/src/platform/windows/gui/stream_file_drop.cpp",
                "apps/desktop/src/platform/windows/gui/stream_titlebar.cpp",
                "apps/desktop/src/platform/windows/gui/native_cursor_win.cpp",
                "apps/desktop/src/platform/windows/gui/session_end_observer.cpp",
                "apps/desktop/src/platform/windows/gui/slint_renderer_probe.cpp",
                "apps/desktop/src/platform/common/gui/opengl_video_renderer.cpp",
                "apps/desktop/src/platform/common/gui/cuda_driver.cpp",
                "apps/desktop/src/platform/common/gui/cuda_opengl_interop.cpp",
                "apps/desktop/src/platform/common/gui/video_renderer_factory_opengl.cpp",
                "apps/desktop/src/platform/windows/gui/runtime/windows_service_runtime.cpp",
                "apps/desktop/src/platform/windows/gui/runtime/windows_display_session.cpp",
                "apps/desktop/src/platform/windows/gui/runtime/vb_cable_setup.cpp",
                "apps/desktop/src/platform/windows/gui/runtime/session_microphone_defaults.cpp",
                "apps/desktop/src/platform/windows/gui/application/portable_service_integration.cpp")
            add_includedirs("apps/desktop/src/platform/common/gui",
                "apps/desktop/src/platform/windows/gui/tray")
            add_includedirs("apps/desktop/src/platform/windows/service",
                "apps/desktop/src/platform/windows/screen_capturer")
        elseif is_os("macosx") then
            before_build(function(target)
                if target:is_rebuilt() then return end
                import("core.project.depend")
                -- Every GUI translation unit includes project headers. A Clang
                -- record containing only its source can silently reuse an old
                -- GuiRuntime layout after a header change.
                for _, file in ipairs(target:dependfiles()) do
                    local info = depend.load(file, {target = target})
                    if info and info.depfiles_format == "gcc" and #(info.files or {}) < 2 then
                        os.rm(file)
                    end
                end
            end)
            add_files("apps/desktop/resources/macos/crossdesk.icns",
                "apps/desktop/resources/macos/status_item.svg",
                {rule = "utils.bin2c", nozeroend = true})
            add_files("apps/desktop/src/platform/macos/gui/runtime/*.mm",
                "apps/desktop/src/platform/macos/gui/tray/*.mm",
                "apps/desktop/src/platform/macos/gui/metal_video_renderer.mm",
                "apps/desktop/src/platform/macos/gui/video_frame_scheduler.mm",
                "apps/desktop/src/platform/macos/gui/video_renderer_factory_metal.mm")
            add_files("apps/desktop/src/platform/macos/gui/window_drag_mac.mm",
                "apps/desktop/src/platform/macos/gui/native_cursor_mac.mm")
            add_mxxflags("-fobjc-arc")
            add_frameworks("Security", "UniformTypeIdentifiers", {public = true})
            add_includedirs("apps/desktop/src/platform/macos/gui",
                "apps/desktop/src/platform/macos/gui/tray")
        elseif is_os("linux") then
            add_links("GL")
            add_syslinks("fribidi", {public = true})
            add_deps("headless_console")
            add_files("apps/desktop/src/platform/linux/linux_unlock.cpp",
                "apps/desktop/src/platform/linux/x11_greeter.cpp",
                "apps/desktop/src/platform/linux/x11_session.cpp",
                "apps/desktop/src/platform/linux/gui/x11_login_application.cpp",
                "apps/desktop/src/platform/linux/device_cli.cpp")
            add_syslinks("systemd", {public = true})
            remove_files("apps/desktop/src/gui/features/devices/virtual_microphone.cpp")
            add_files("apps/desktop/src/platform/linux/virtual_microphone/crossdesk_microphone.cpp",
                "apps/desktop/src/platform/linux/gui/tray/linux_tray.cpp",
                "apps/desktop/src/platform/linux/gui/wayland_activation.cpp",
                "apps/desktop/src/platform/linux/gui/wayland_restore_shortcut.cpp",
                "apps/desktop/src/platform/linux/input/wayland_keyboard_state.cpp",
                "apps/desktop/src/platform/linux/gui/cuda_graphics.cpp",
                "apps/desktop/src/platform/common/gui/opengl_video_renderer.cpp",
                "apps/desktop/src/platform/common/gui/cuda_driver.cpp",
                "apps/desktop/src/platform/common/gui/cuda_opengl_interop.cpp",
                "apps/desktop/src/platform/common/gui/video_renderer_factory_opengl.cpp")
            add_includedirs("apps/desktop/src/platform/common/gui",
                "apps/desktop/src/platform/linux/gui/tray",
                "apps/desktop/src/platform/linux/common")
        end

    if is_os("windows") then
        target("windows_hdr_capture")
            set_kind("static")
            add_files("apps/desktop/src/platform/windows/screen_capturer/hdr_capture.cpp")
            add_includedirs("apps/desktop/src/platform/windows/screen_capturer")
            add_syslinks("d3dcompiler", "d3d11", "dxgi", "user32", {public = true})

        target("wgc_plugin")
            set_kind("shared")
            add_packages("libyuv")
            add_deps("rd_log", "path_manager", "crossdesk_wire", "windows_hdr_capture")
            add_defines("CROSSDESK_WGC_PLUGIN_BUILD=1")
            -- Keep the project on C++17 while C++/WinRT still falls back to
            -- MSVC's deprecated experimental coroutine header.
            add_defines("_SILENCE_EXPERIMENTAL_COROUTINE_DEPRECATION_WARNINGS")
            add_links("windowsapp")
            add_files("apps/desktop/src/platform/windows/screen_capturer/screen_capturer_wgc.cpp",
                "apps/desktop/src/platform/windows/screen_capturer/wgc_session_impl.cpp",
                "apps/desktop/src/platform/windows/screen_capturer/wgc_plugin_entry.cpp")
            add_files("apps/desktop/resources/windows/wgc_plugin.rc",
                {defines = windows_resource_defines})
            add_includedirs("apps/desktop/src/common", "apps/desktop/src/screen_capturer",
                "apps/desktop/src/platform/windows/screen_capturer",
                "deps/submodules/minirtc/src/api")

        target("crossdesk_unlock")
            set_kind("shared")
            add_files("apps/desktop/src/platform/windows/unlock/*.cpp",
                "apps/desktop/src/platform/windows/unlock/credential_provider.def")
            add_syslinks("Advapi32", "Wtsapi32", "Credui", "Crypt32", "Secur32", "Shlwapi", "Ole32", "Uuid")

        target("crossdesk_service")
            set_kind("binary")
            add_packages("nlohmann_json")
            add_includedirs("libs/wire/include")
            add_deps("rd_log", "path_manager", "windows_unattended_config",
                "single_instance", "autostart")
            if is_config("CROSSDESK_PORTABLE", true) then
                add_defines("CROSSDESK_PORTABLE=1")
            end
            add_links("Advapi32", "Wtsapi32", "Ole32", "Userenv")
            add_deps("windows_virtual_display")
            add_files("apps/desktop/src/platform/windows/service/main.cpp",
                "apps/desktop/src/platform/windows/service/service_host.cpp",
                "apps/desktop/src/platform/windows/service/rdp_session_handoff.cpp")
            add_files("apps/desktop/resources/windows/crossdesk_service.rc",
                {defines = windows_resource_defines})
            add_includedirs("apps/desktop/src/platform/windows/service",
                "apps/desktop/src/platform/windows/screen_capturer")

        target("crossdesk_session_helper")
            set_kind("binary")
            add_deps("wgc_plugin", {inherit = false})
            add_packages("libyuv", "nlohmann_json")
            add_deps("rd_log", "path_manager", "windows_hdr_capture")
            add_deps("windows_virtual_display")
            add_links("Advapi32", "User32", "Wtsapi32", "Gdi32", "d3d11", "dxgi", "RuntimeObject")
            add_files("apps/desktop/src/platform/windows/service/session_helper_main.cpp")
            add_files("apps/desktop/resources/windows/crossdesk_session_helper.rc",
                {defines = windows_resource_defines})
            add_includedirs("apps/desktop/src/common",
                  "apps/desktop/src/screen_capturer", "deps/submodules/minirtc/src/api",
                "apps/desktop/src/platform/windows/service",
                "apps/desktop/src/platform/windows/screen_capturer",
                "apps/desktop/src/platform/windows/virtual_display")
            add_includedirs("apps/desktop/src/platform/windows/input",
                "apps/desktop/src/platform/common/input")
            add_includedirs("libs/wire/include")
    end

    target("crossdesk")
        set_kind("binary")
        add_deps("rd_log", "desktop_common", "gui", "single_instance")
        if not is_config("CROSSDESK_PORTABLE", true) then
            add_deps("crossdesk_updater", {inherit = false})
        end
        add_files("apps/desktop/src/app/*.cpp")
        add_includedirs("apps/desktop/src", "apps/desktop/src/app", {public = true})
        if is_os("windows") then
            add_files("apps/desktop/src/platform/windows/service/autostart_control.cpp",
                "apps/desktop/src/platform/windows/service/autostart_state.cpp")
            add_files("apps/desktop/src/platform/windows/service/service_host.cpp",
                "apps/desktop/src/platform/windows/service/rdp_session_handoff.cpp")
            add_includedirs("apps/desktop/src/platform/windows/service",
                "apps/desktop/src/platform/windows/screen_capturer")
            add_links("Advapi32", "Wtsapi32", "Ole32", "Userenv")
            add_deps("wgc_plugin", "crossdesk_service", "crossdesk_session_helper")
            if not is_config("CROSSDESK_PORTABLE", true) then
                add_deps("crossdesk_unlock", "crossdesk_install_files", {inherit = false})
            end
            add_files(crossdesk_windows_resource, {defines = windows_resource_defines})
            before_build(function(target)
                import("core.project.depend")
                -- RC does not report files embedded via RCDATA as dependencies.
                local script = path.join(os.projectdir(), "apps/desktop/resources/windows/install_vb_cable.ps1")
                local object = target:objectfile(crossdesk_windows_resource)
                depend.on_changed(function() os.tryrm(object) end,
                    {dependfile = target:dependfile(object) .. ".vbcable", files = {script}, values = {hash.sha256(script)}})
            end)
        elseif is_os("macosx") then
            -- Debuggers can launch the binary without xmake run's library path.
            if is_mode("debug") then add_rpathdirs("@executable_path") end
            -- xmake run starts the bare executable. TCC also needs the usage
            -- description when there is no application bundle on disk.
            add_ldflags("-Wl,-sectcreate,__TEXT,__info_plist," ..
                path.join(os.projectdir(), "apps/desktop/resources/macos/microphone_usage.plist"), {force = true})
        elseif is_os("linux") then
            add_files("apps/desktop/src/platform/linux/headless/headless_session.cpp")
        end
        add_rules("crossdesk.slint_runtime")
        if is_os("macosx") then
            after_build(function(target)
                import("core.project.depend")
                local desktop = path.join(os.projectdir(), "apps/desktop")
                local script = path.join(desktop, "scripts/macos/bundle_microphone.sh")
                local package = path.join(target:targetdir(), "CrossDeskMicrophone.pkg")
                depend.on_changed(function()
                    os.vrunv("bash", {script, package})
                end, {dependfile = target:dependfile(package), changed = not os.isfile(package),
                    files = {script, path.join(desktop, "resources/macos/CrossDeskMicrophone-Info.plist"),
                        path.join(desktop, "src/platform/macos/virtual_microphone/crossdesk_microphone.cpp")}})
            end)
        elseif is_os("windows") then
            after_build(copy_windows_driver_packages)
        end
end
