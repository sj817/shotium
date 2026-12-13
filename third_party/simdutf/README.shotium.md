# Shotium integration

The only interfaces needed by the engine are Base64 in `base/simdutf_shim.cc`
and `net/base/base64.cc`, and UTF-16 to UTF-8 conversion and length in
`third_party/blink/renderer/platform/wtf/text/utf8.cc`. The
`SIMDUTF_SHOT_SUBSET` block in the amalgamated header selects those upstream
features. Keep it when refreshing the single-header distribution. All CPU
backends supported by the build remain available.

Several feature switches alter the virtual interface. Keep the define on
the public header config so all translation units agree. Check new direct
callers when updating. Character set sniffing and decoding of web resources
are handled separately by Blink, CED and ICU.
