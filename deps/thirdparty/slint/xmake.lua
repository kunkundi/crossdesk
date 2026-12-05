local wayland_keyboard_patch = path.join(os.scriptdir(), "patches/0.30.13-wayland-keyboard-observer.patch")

package("slint")
    set_homepage("https://slint.dev")
    set_description("Declarative GUI toolkit for C++")
    set_license("GPL-3.0-only OR LicenseRef-Slint-Royalty-free-2.0 OR LicenseRef-Slint-Software-3.0")

    add_urls("https://github.com/slint-ui/slint/archive/refs/tags/v$(version).tar.gz",
             "https://github.com/slint-ui/slint.git")
    add_versions("1.17.1", "68222567f8c70ff677cd4a98cd94fb4765ac0f797eb8f8608a646911c908dc2a")

    add_configs("mouse_button_grab", {description = "Keep pointer capture until the last button is released", default = true, type = "boolean", readonly = true})
    add_patches("1.17.1", path.join(os.scriptdir(), "patches/1.17.1-mouse-button-grab.patch"),
        "d40a48b5a8520c2368c6e1be12a2fd20a1dc545b414c8382f1c51b321020fa73")

    add_configs("relative_mouse", {description = "Capture native relative pointer motion for games", default = true, type = "boolean", readonly = true})
    add_patches("1.17.1", path.join(os.scriptdir(), "patches/1.17.1-relative-mouse.patch"),
        "999d55266d93975670e7ac6a79d00dd16fdaf937a89f0e0d8f2fd6f7582ccd4f")
    add_configs("relative_mouse_handoff", {description = "Place the cursor after ungrabbing and before showing it", default = true, type = "boolean", readonly = true})
    add_patches("1.17.1", path.join(os.scriptdir(), "patches/1.17.1-relative-mouse-handoff.patch"),
        "31c5ed71dfd08cb85e1435ea2e623005b0939478de6359de445a93fe91076220")

    add_configs("native_file_drop", {description = "Forward native file drops to their destination window", default = true, type = "boolean", readonly = true})
    add_patches("1.17.1", path.join(os.scriptdir(), "patches/1.17.1-native-file-drop.patch"),
        "c325ca392d83b4689977406730904bcb15cd9d9afb9b3630d9b004da4d52afe7")

    if is_plat("windows", "linux") then
        add_configs("video_redraw", {description = "Queue externally paced stream frames directly", default = true, type = "boolean", readonly = true})
        add_patches("1.17.1", path.join(os.scriptdir(), "patches/1.17.1-video-redraw.patch"),
            "75be3d027473a005abb6a4a536e8630d768043c09657bce26927ff5955efb1f6")
    end

    if is_plat("linux") then
        add_configs("winit_caps_lock", {description = "Forward Caps Lock in Slint window key events", default = true, type = "boolean", readonly = true})
        add_patches("1.17.1", path.join(os.scriptdir(), "patches/1.17.1-winit-caps-lock.patch"),
            "b39fa3be03cb6c4a83f5eb1baa8b52933c18f525fdcab31b0de75fbd4d941e1d")
        add_configs("winit_right_alt", {description = "Preserve right Alt in Slint window key events", default = true, type = "boolean", readonly = true})
        add_patches("1.17.1", path.join(os.scriptdir(), "patches/1.17.1-winit-right-alt.patch"),
            "f4bab902fdfce4aa13ab4bba260a4d65345bb0565763d94fdbcc87e901bf3c7b")

        -- Slint 1.17.1 only exposes a context-wide xdg app id. Keep a window
        -- override through deferred native creation and hide/show on both
        -- X11 and Wayland. Include the extension in the package cache key.
        add_configs("per_window_xdg_app_id", {description = "Support per-window XDG application IDs", default = true, type = "boolean", readonly = true})
        add_patches("1.17.1", path.join(os.scriptdir(), "patches/1.17.1-per-window-xdg-app-id.patch"),
            "86aedd42960c6e1b0f9d2a37ee5681bff177f166ee7aa77fee4b18c72fbff3d3")
    elseif is_plat("macosx") then
        -- AccessKit/accesskit#835 preserves AppKit's KVO subclass when an
        -- observed Slint window closes. Keep the fixed runtime in its own cache.
        add_configs("accesskit_macos_kvo", {description = "Preserve AppKit observers on window teardown", default = true, type = "boolean", readonly = true})
        add_patches("1.17.1", path.join(os.scriptdir(), "patches/1.17.1-macos-accesskit-kvo.patch"),
            "ed51c3125bad6a69fe5dcf212c5c8a0c360ab97c6e1095afe7e10bd5ec3b1b96")
    end

    add_configs("shared", {description = "Build the Slint runtime as a shared library", default = true, type = "boolean", readonly = true})
    if is_plat("linux", "windows") then
        add_resources("1.17.1", "winit", "https://static.crates.io/crates/winit/winit-0.30.13.crate#/winit-0.30.13.tar.gz",
            "a6755fa58a9f8350bd1e472d4c3fcc25f824ec358933bba33306d0b63df5978d")
        add_patches("1.17.1", path.join(os.scriptdir(), "patches/1.17.1-local-winit.patch"),
            "2af75ba8c202b32124a1b20cc6a40189d390e5778c31683041707440fa3c2949")
    end
    if is_plat("linux") then
        add_configs("wayland_keyboard_observer", {description = "Observe focused Wayland keyboard events in dispatch order", default = true, type = "boolean", readonly = true})
    end
    if is_plat("windows") then
        add_configs("redraw_on_show", {description = "Repaint the client area when a Win32 window is shown", default = true, type = "boolean", readonly = true})
        add_patches("1.17.1", path.join(os.scriptdir(), "patches/1.17.1-windows-show-redraw.patch"),
            "bd2495efe6d9af8d26843a7f458a40df2a85a2998c4e3c3e9e758df1fdfed0ed")
        -- Winit 0.30.13 tests the zero-valued MOUSE_MOVE_RELATIVE flag. Absolute
        -- tablet / virtual-desktop coordinates would become large camera deltas.
        add_configs("extra_font_fallback", {description = "Support language-specific UI font fallback", default = true, type = "boolean", readonly = true})
        add_patches("1.17.1", path.join(os.scriptdir(), "patches/1.17.1-windows-font-fallback.patch"),
            "73f8a640434652fd4792d7e2da8393417edb9a73ab7b2a88b854f4f6b1412950")
        -- Include CRT linkage in the package hash so cached /MD builds are not reused.
        add_configs("static_crt", {description = "Statically link the Windows C runtime", default = true, type = "boolean", readonly = true})
    end

    add_deps("cmake~slint >=3.21 <4.0", {host = true, private = true, system = false})
    if is_plat("windows") and is_arch("x86") then
        add_configs("rust_target", {default = "i686-pc-windows-msvc", type = "string", readonly = true})
        add_deps("rust 1.92.0", {host = true, private = true, system = false,
            configs = {std_target = "i686-pc-windows-msvc"}})
    else
        add_deps("rust 1.92.0", {host = true, private = true, system = false})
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
        if package:is_plat("linux") and not os.isfile("crossdesk-winit/src/platform_impl/linux/wayland/event_loop/keyboard_observer.rs") then
            os.vrunv("git", {"apply", "--directory=crossdesk-winit", wayland_keyboard_patch})
        end
        if package:is_plat("windows") then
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
            envs.CARGO_ENCODED_RUSTFLAGS = (rustflags ~= "" and rustflags .. "\31" or "") ..
                "-Ctarget-feature=+crt-static"
        elseif package:is_plat("macosx") then
            -- Rust 1.92's implicit debuginfo stripping can misalign Mach-O
            -- LINKEDIT string pools, which macOS 27 rejects (rust-lang/rust#157750).
            -- Set both profiles explicitly, including their build dependencies.
            envs = cmake.buildenvs(package)
            envs.CARGO_PROFILE_RELEASE_STRIP = "none"
            envs.CARGO_PROFILE_DEV_STRIP = "none"
        end
        cmake.install(package, configs, {envs = envs})
    end)

    on_test(function(package)
        assert(package:check_cxxsnippets({test = [[
            void test() { slint::SharedString value("Slint"); }
        ]]}, {includes = "slint.h", configs = {languages = "c++20"}}), "Slint C++ compile/link check failed")
        assert(os.isfile(path.join(package:installdir(), "bin", is_host("windows") and "slint-compiler.exe" or "slint-compiler")), "slint-compiler was not installed")
    end)
package_end()
