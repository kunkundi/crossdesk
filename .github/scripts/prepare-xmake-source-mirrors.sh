#!/usr/bin/env bash
set -eu

# These release archives are byte-identical to the ones pinned by the recipes.
# Leave the original Xmake download path available when a mirror is unavailable.
archives=$(mktemp -d "${RUNNER_TEMP:?}/crossdesk-source-archives.XXXXXX")
mirror() {
    local name=$1 sha=$2 url=$3
    if curl --fail --silent --show-error --location --connect-timeout 5 --max-time 30 \
            --output "$archives/$name.part" "$url" &&
        (cd "$archives" && printf '%s  %s.part\n' "$sha" "$name" | sha256sum -c -); then
        mv "$archives/$name.part" "$archives/$name"
    else
        rm -f "$archives/$name.part"
        printf 'Could not verify %s from the mirror. Xmake can use its original source.\n' "$name" >&2
    fi
}

mirror pcre2-10.47.tar.gz c08ae2388ef333e8403e670ad70c0a11f1eed021fd88308d7e02f596fcd9dc16 \
    https://snapshot.debian.org/archive/debian/20251022T000000Z/pool/main/p/pcre2/pcre2_10.47.orig.tar.gz
mirror upnp-libpsl-0.21.5.tar.gz 1dcc9ceae8b128f3c0b3f654decd0e1e891afc6ff81098f227ef260449dae208 \
    https://sources.buildroot.net/libpsl/libpsl-0.21.5.tar.gz

if compgen -G "$archives/*.tar.gz" > /dev/null && ! xmake g --pkg_searchdirs="$archives"; then
    printf 'Could not configure the mirror directory. Continuing with the Xmake recipe sources.\n' >&2
fi
