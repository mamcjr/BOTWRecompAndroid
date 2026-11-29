# Embed little-endian SPIR-V as aligned host uint32_t arrays.
file(WRITE "${OUTPUT}" "/* Generated from Leegao bcn_layer shader-v3 (MIT). */\n")
foreach(shader s3tc bc7 astc_encoder)
    file(READ "${SHADERS}/${shader}.spv" words HEX)
    string(REGEX REPLACE "(..)(..)(..)(..)" "0x\\4\\3\\2\\1,\n" words "${words}")
    file(APPEND "${OUTPUT}" "static const uint32_t bc_astc_${shader}_spv[] = {\n${words}};\n")
endforeach()
