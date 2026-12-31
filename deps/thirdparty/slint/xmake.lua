local wayland_keyboard_patch = path.join(os.scriptdir(), "patches/0.30.13-wayland-keyboard-observer.patch")
local x11_window_state_patch = path.join(os.scriptdir(), "patches/1.19.1-x11-window-state.patch")

package("slint")
    set_homepage("https://slint.dev")
    set_description("Declarative GUI toolkit for C++")
    set_license("GPL-3.0-only OR LicenseRef-Slint-Royalty-free-2.0 OR LicenseRef-Slint-Software-3.0")

    add_urls("https://github.com/slint-ui/slint/archive/refs/tags/v$(version).tar.gz",
             "https://github.com/slint-ui/slint.git")
    add_versions("1.19.1", "9c921f375de12fcf8647ddf076cf13af579b5cff61db5800e378cbedea9bff19")

    add_configs("timer_destruction", {description = "Cancel pending callbacks when their timer is destroyed", default = true, type = "boolean", readonly = true})
    add_patches("1.19.1", path.join(os.scriptdir(), "patches/1.19.1-timer-destruction.patch"),
        "97811111d46b5f917ecbb4b797c6152336cd13338036648e101782dacc193ff9")

    add_configs("mouse_button_grab", {description = "Keep pointer capture until the last button is released", default = true, type = "boolean", readonly = true})
    add_patches("1.19.1", path.join(os.scriptdir(), "patches/1.19.1-mouse-button-grab.patch"),
        "5cd0173d180378ca17a4e16010784bdb623b6e2550c7ed8a4a0ffae6d684fd3b")

    add_configs("relative_mouse", {description = "Capture native relative pointer motion for games", default = true, type = "boolean", readonly = true})
    add_patches("1.19.1", path.join(os.scriptdir(), "patches/1.19.1-relative-mouse.patch"),
        "624cf3280b25cfbee35dae7e02177d09b2638f020696d34870367311f66cf39c")
    add_configs("relative_mouse_handoff", {description = "Place the cursor after ungrabbing and before showing it", default = true, type = "boolean", readonly = true})
    add_patches("1.19.1", path.join(os.scriptdir(), "patches/1.19.1-relative-mouse-handoff.patch"),
        "162eb65de4ca7d0ee98a2d78919373c77b5b24ffadd9a83126f35a6a007d8ffd")

    add_configs("native_file_drop", {description = "Forward native file drops to their destination window", default = true, type = "boolean", readonly = true})
    add_patches("1.19.1", path.join(os.scriptdir(), "patches/1.19.1-native-file-drop.patch"),
        "c6a0a0c3b36e4d0e57435a8b7874c6177ee5259679fb987539c78b889f7f3ba4")

    if is_plat("macosx") then
        add_configs("precise_scroll", {description = "Identify native pixel scroll events during dispatch", default = true, type = "boolean", readonly = true})
        add_patches("1.19.1", path.join(os.scriptdir(), "patches/1.19.1-macos-precise-scroll.patch"),
            "6e99c187928d94f22d0cfa1471b496332dfb25780e5b2a1bac71e800e4cf3ac0")

        -- Preserve the original NSWindow alpha across repeated shows before the first frame (Slint #15262).
        add_configs("first_frame_alpha", {description = "Preserve window opacity until the first frame", default = true, type = "boolean", readonly = true})
        add_patches("1.19.1", path.join(os.scriptdir(), "patches/1.19.1-macos-first-frame-alpha.patch"),
            "5e663fc17a2c37fb89236a1707ba0d791145f3e460c69b982c27c1bcacca525d")
    end

    if is_plat("windows", "linux") then
        add_configs("video_redraw", {description = "Queue externally paced stream frames directly", default = true, type = "boolean", readonly = true})
        add_patches("1.19.1", path.join(os.scriptdir(), "patches/1.19.1-video-redraw.patch"),
            "ade8b5a35b5fd1afb6d16ef9cf595a55413f7e4dca9e601480173f71dd5939ad")
    end

    if is_plat("linux") then
        add_configs("winit_caps_lock", {description = "Forward Caps Lock in Slint window key events", default = true, type = "boolean", readonly = true})
        add_patches("1.19.1", path.join(os.scriptdir(), "patches/1.19.1-winit-caps-lock.patch"),
            "d60bfb7426a9713d0426bab4e99f97504125ab5ba6a75dc1d960023e82b4b3b8")
        add_configs("winit_right_alt", {description = "Preserve right Alt in Slint window key events", default = true, type = "boolean", readonly = true})
        add_patches("1.19.1", path.join(os.scriptdir(), "patches/1.19.1-winit-right-alt.patch"),
            "a4a1c511be5ed8e86bae70ba3457594e7fa0b08bfb53642eeb991d69ba989f38")

        -- Slint 1.19.1 only exposes a context-wide xdg app id. Keep a window
        -- override through deferred native creation and hide/show on both
        -- X11 and Wayland. Include the extension in the package cache key.
        add_configs("per_window_xdg_app_id", {description = "Support per-window XDG application IDs", default = true, type = "boolean", readonly = true})
        add_patches("1.19.1", path.join(os.scriptdir(), "patches/1.19.1-per-window-xdg-app-id.patch"),
            "f1b41faf65cc59c8c45be798e80540096c137577e61b12d9da372d34958ae941")
    end

    add_configs("shared", {description = "Build the Slint runtime as a shared library", default = true, type = "boolean", readonly = true})
    if is_plat("linux", "windows") then
        add_resources("1.19.1", "winit", "https://static.crates.io/crates/winit/winit-0.30.13.crate#/winit-0.30.13.tar.gz",
            "a6755fa58a9f8350bd1e472d4c3fcc25f824ec358933bba33306d0b63df5978d")
        add_patches("1.19.1", path.join(os.scriptdir(), "patches/1.19.1-local-winit.patch"),
            "26cc183394e6391398ce25b5db3f6cd0eb468a212e1fad6dfb87b0bea5f2b665")
    end
    if is_plat("linux") then
        add_configs("wayland_keyboard_observer", {description = "Observe focused Wayland keyboard events in dispatch order", default = true, type = "boolean", readonly = true})
        add_configs("x11_window_state", {description = "Track X11 minimize and restore notifications", default = true, type = "boolean", readonly = true})
    end
    if is_plat("windows") then
        add_configs("redraw_after_map", {description = "Redraw Win32 windows after first show and tray restore", default = true, type = "boolean", readonly = true})
        add_patches("1.19.1", path.join(os.scriptdir(), "patches/1.19.1-windows-show-redraw.patch"),
            "8893fc673cdd0bfab3eb9a2c748cd6528ce7198cb3988271fb70eb8359996f49")
        add_configs("extra_font_fallback", {description = "Support language-specific UI font fallback", default = true, type = "boolean", readonly = true})
        add_patches("1.19.1", path.join(os.scriptdir(), "patches/1.19.1-windows-font-fallback.patch"),
            "c3eba5baeab0314e4432718b16d3078a71f3ab3238231834940ba0fde3bbdff1")
        -- Include CRT linkage in the package hash so cached /MD builds are not reused.
        add_configs("static_crt", {description = "Statically link the Windows C runtime", default = true, type = "boolean", readonly = true})
    end

    add_deps("cmake~slint >=3.21 <4.0", {host = true, private = true, system = false})
    if is_plat("windows") and is_arch("x86") then
        add_configs("rust_target", {default = "i686-pc-windows-msvc", type = "string", readonly = true})
        add_deps("rust 1.95.0", {host = true, private = true, system = false,
            configs = {std_target = "i686-pc-windows-msvc"}})
    else
        add_deps("rust 1.95.0", {host = true, private = true, system = false})
    end

    on_load(function(package)
        if package:is_plat("linux") then
            package:add("deps", "fontconfig", {private = true, system = false})
        end
        package:add("includedirs", "include/slint")
        if package:is_plat("windows") then
            package:add("links", "slint_cpp.dll")
        else
            package:add("links", "slint_cpp")
        end
    end)

    on_install("windows", "linux", "macosx", function(package)
        for _, dep in ipairs(package:orderdeps()) do
            if dep:name() == "cmake" and dep:label() == "slint" then
                os.addenv("PATH", dep:installdir("bin"))
                import("core.cache.detectcache"):set2("find_program", "cmake", nil)
                break
            end
        end
        local use_macos_metal = package:is_plat("macosx")
        local configs = {
            "-DSLINT_BUILD_TESTING=OFF",
            "-DSLINT_BUILD_EXAMPLES=OFF",
            "-DSLINT_FEATURE_INTERPRETER=OFF",
            "-DSLINT_FEATURE_LIVE_PREVIEW=OFF",
            "-DSLINT_FEATURE_TESTING=OFF",
            "-DSLINT_FEATURE_SYSTEM_TESTING=OFF",
            "-DSLINT_FEATURE_MCP=OFF",
            "-DSLINT_FEATURE_BACKEND_QT=OFF",
            "-DSLINT_FEATURE_RENDERER_SKIA=" .. (use_macos_metal and "ON" or "OFF"),
            "-DSLINT_FEATURE_RENDERER_SKIA_OPENGL=OFF",
            "-DSLINT_FEATURE_RENDERER_SKIA_VULKAN=OFF",
            "-DSLINT_FEATURE_RENDERER_FEMTOVG=" .. (use_macos_metal and "OFF" or "ON"),
            "-DSLINT_FEATURE_RENDERER_FEMTOVG_WGPU=OFF",
            "-DSLINT_FEATURE_RENDERER_SOFTWARE=ON",
            "-DSLINT_STYLE=fluent",
            "-DBUILD_SHARED_LIBS=ON"
        }
        local cmake = import("package.tools.cmake")
        local envs
        if package:is_plat("windows", "linux") then
            if not os.isfile("crossdesk-winit/Cargo.toml") then
                os.cp(path.join(package:resourcedir("winit"), "winit-0.30.13"), "crossdesk-winit")
            end
        end
        if package:is_plat("linux") then
            if not os.isfile("crossdesk-winit/src/platform_impl/linux/wayland/event_loop/keyboard_observer.rs") then
                os.vrunv("git", {"apply", "--directory=crossdesk-winit", wayland_keyboard_patch})
            end
            -- This patch spans Slint and the local winit source copied above.
            if not io.readfile("crossdesk-winit/src/event.rs"):find("X11WindowStateChanged", 1, true) then
                os.vrunv("git", {"apply", x11_window_state_patch})
            end
        end
        if package:is_plat("windows") then
            -- Winit 0.30.13 tests the zero-valued MOUSE_MOVE_RELATIVE flag. Absolute
            -- tablet / virtual-desktop coordinates would become large camera deltas.
            local raw_input = "crossdesk-winit/src/platform_impl/windows/event_loop.rs"
            io.replace(raw_input, "use windows_sys::Win32::Devices::HumanInterfaceDevice::MOUSE_MOVE_RELATIVE;",
                "use windows_sys::Win32::Devices::HumanInterfaceDevice::MOUSE_MOVE_ABSOLUTE;", {plain = true})
            io.replace(raw_input, "if util::has_flag(mouse.usFlags as u32, MOUSE_MOVE_RELATIVE)",
                "if !util::has_flag(mouse.usFlags as u32, MOUSE_MOVE_ABSOLUTE)", {plain = true})
            local rc = assert(package:build_getenv("mrc"),
                "failed to find the Windows resource compiler")
            rc = rc:gsub("\\", "/")
            table.insert(configs, "-DCMAKE_RC_COMPILER=" .. rc)
            table.insert(configs, "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded")
            -- The packaged toolchain lives outside rustup. Skip cached rustup discovery on retries.
            local rust = package:dep("rust")
            table.insert(configs, "-DRust_RESOLVE_RUSTUP_TOOLCHAINS=OFF")
            table.insert(configs, "-DRust_COMPILER=" .. rust:installdir("bin/rustc.exe"):gsub("\\", "/"))
            table.insert(configs, "-DRust_CARGO=" .. rust:installdir("bin/cargo.exe"):gsub("\\", "/"))
            if package:config("rust_target") then
                table.insert(configs, "-DRust_CARGO_TARGET=" .. package:config("rust_target"))
            end

            -- Slint is a Rust cdylib: CMake's /MT setting alone does not affect it.
            -- Encoded flags take precedence over RUSTFLAGS set by Corrosion.
            envs = cmake.buildenvs(package)
            local rustflags = os.getenv("CARGO_ENCODED_RUSTFLAGS")
            if rustflags == nil then
                rustflags = table.concat((os.getenv("RUSTFLAGS") or ""):split("%s+"), "\31")
            end
            -- Link YY-Thunks into slint_cpp.dll and its Rust binaries so the
            -- Win8/Win10+ imports from rust std / winit resolve on Windows 7.
            -- Do not set /SUBSYSTEM here: console binaries would then
            -- require WinMain and fail to link.
            if is_config("CROSSDESK_WIN7", true) then
                local thunk_obj = path.join(os.projectdir(),
                    "deps/thirdparty/yy-thunks/objs/x64/YY_Thunks_for_Win7.obj")
                assert(os.isfile(thunk_obj),
                    "YY-Thunks object not found: " .. thunk_obj)
                local encoded = {thunk_obj:gsub("\\", "/")}
                local link_args = "-Clink-arg=" .. encoded[1]
                rustflags = (rustflags ~= "" and rustflags .. "\31" or "") .. link_args
            end
            envs.CARGO_ENCODED_RUSTFLAGS = (rustflags ~= "" and rustflags .. "\31" or "") ..
                "-Ctarget-feature=+crt-static"
        elseif package:is_plat("macosx") then
            -- Rust's implicit debuginfo stripping can misalign Mach-O
            -- LINKEDIT string pools, which macOS 27 rejects (rust-lang/rust#157750).
            -- Set both profiles explicitly, including their build dependencies.
            envs = cmake.buildenvs(package)
            envs.CARGO_PROFILE_RELEASE_STRIP = "none"
            envs.CARGO_PROFILE_DEV_STRIP = "none"
        end
        cmake.install(package, configs, {envs = envs})
        if is_config("CROSSDESK_WIN7", true) then
            -- The Rust windows crate uses raw-dylib imports from combase.dll
            -- for CoCreateFreeThreadedMarshaler/CoTaskMemAlloc. Both live in
            -- ole32.dll since Windows 2000; combase.dll does not exist on
            -- Windows 7. Rewriting the import DLL name keeps the same symbols
            -- resolving from ole32.
            local dll = path.join(package:installdir(), "lib", "slint_cpp.dll")
            if os.isfile(dll) then
                local file = io.open(dll, "rb")
                local data = file:read("*a")
                file:close()
                local needle, repl = "combase.dll\0", "ole32.dll\0\0"
                if data:find(needle, 1, true) then
                    local parts, pos = {}, 1
                    while true do
                        local hit = data:find(needle, pos, true)
                        if not hit then break end
                        table.insert(parts, data:sub(pos, hit - 1) .. repl)
                        pos = hit + #needle
                    end
                    table.insert(parts, data:sub(pos))
                    file = io.open(dll, "wb")
                    file:write(table.concat(parts))
                    file:close()
                    print("patched combase.dll import to ole32.dll: " .. dll)
                end
            end
        end
    end)

    on_test(function(package)
        assert(package:check_cxxsnippets({test = [[
            void test() { slint::SharedString value("Slint"); }
        ]]}, {includes = "slint.h", configs = {languages = "c++20"}}), "Slint C++ compile/link check failed")
        assert(os.isfile(path.join(package:installdir(), "bin", is_host("windows") and "slint-compiler.exe" or "slint-compiler")), "slint-compiler was not installed")
    end)
package_end()
