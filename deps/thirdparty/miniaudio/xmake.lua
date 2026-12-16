package("crossdesk_miniaudio")
    set_base("miniaudio")

    -- Unsigned division turns quiet negative samples into loud spikes on 5.1 inputs.
    add_patches("0.11.21", path.join(os.scriptdir(), "patches/0.11.21-signed-mono-downmix.patch"),
        "d70813c9f1252f6185e1db7c173278dae4c3117d19c36157b4881bf9e9aa9c0a")
package_end()
