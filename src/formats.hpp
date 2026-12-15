#pragma once

#include <array>

// Extensions offered in the File association dialog (from the PlayZero note).
// MIDI (.mid/.midi) is intentionally not listed in the first build: no MIDI
// synthesizer is bundled yet, so associating it would hand PlayZero files it
// cannot play.
inline constexpr std::array<const wchar_t*, 57> kAssociationFormats = {
    L".wav",  L".wave", L".mp3",  L".flac", L".ogg",  L".oga",  L".opus", L".aac",
    L".m4a",  L".aiff", L".aif",  L".aifc", L".wma",  L".alac", L".ape",  L".wv",
    L".mp2",  L".mpa",  L".mp1",  L".mpc",  L".mpp",  L".mp+",  L".tta",  L".caf",
    L".au",   L".snd",  L".amr",  L".awb",  L".ac3",  L".eac3", L".dts",  L".m4b",
    L".spx",  L".bwf",  L".w64",  L".rf64", L".dsf",  L".dff",  L".voc",  L".shn",
    L".tak",  L".8svx", L".iff",  L".adts", L".3g2",  L".wmv",  L".asf",  L".flv",
    L".mod",  L".xm",   L".it",   L".s3m",  L".sid",  L".nsf",  L".spc",  L".vgm",
    L".vgz"
};
