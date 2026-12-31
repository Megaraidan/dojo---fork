# Turns one of shaders/*.glsl (written for Vulkan) into a C header holding the same shader as a
# string literal, rewritten for OpenGL 4.5 core. Invoked by CMakeLists.txt once per shader:
#
#   cmake -DINPUT_FILE=shaders/draw.vert -DOUTPUT_FILE=.../gl_draw_vert.h \
#         -DSYMBOL=glsl_draw_vert -P tools/embed_shader.cmake
#
# The rewrites are the textual differences between the two APIs for these shaders:
#   #version 450                                        -> #version 450 core
#   layout(push_constant) uniform Push { ... };       -> layout(std140, binding = 0) uniform Push {
#                                                        vec4 rect; vec4 extra; vec4 params; };
#   layout(set = 0, binding = N)                      -> layout(binding = N)
#   gl_VertexIndex                                    -> gl_VertexID
# The Push block is canonicalised (rect/extra/params, and `area` becomes `rect` in draw.vert) because
# OpenGL requires a uniform block declared in two stages to be declared identically in both, while
# Vulkan tolerates the per-stage differences in the sources.
#
# paint.frag and downsample.frag index the source by gl_FragCoord, and present.frag samples a source
# texture by uv / texelFetch row. The OpenGL backend renders with glClipControl(GL_UPPER_LEFT, ...)
# (see src/gl_renderer.c), which flips clip-space Y but not gl_FragCoord, texture rows, glScissor or
# glReadPixels (ARB_clip_control issues 12 and 33). So in the GL copies of those three shaders the
# FragCoord row and the sampled texture row are taken from the top instead:
#   paint:      extra.w is the surface's height in device pixels
#   downsample: extra.w is the source texture's height in device pixels, and the destination is the
#               native texture's top band, so extra.w - gl_FragCoord.y is the row from the top
#   present:    a sampled row r (from the bottom, as GL textures are) is textureHeight - 1 - r

if(NOT DEFINED INPUT_FILE OR NOT DEFINED OUTPUT_FILE OR NOT DEFINED SYMBOL)
    message(FATAL_ERROR "embed_shader.cmake needs INPUT_FILE, OUTPUT_FILE and SYMBOL")
endif()

file(READ "${INPUT_FILE}" text)

# #version 450 -> #version 450 core (the first line of every shader).
string(REPLACE "#version 450" "#version 450 core" text "${text}")

# The push-constant block, canonicalised for every stage (see the header comment).
string(REGEX REPLACE "layout\\(push_constant\\) uniform Push \\{[^}]*\\};"
    "layout(std140, binding = 0) uniform Push {\n    vec4 rect;\n    vec4 extra;\n    vec4 params;\n};"
    text "${text}")
string(REPLACE "area" "rect" text "${text}")

# Descriptor sets have no GL equivalent: the binding alone names the texture unit.
string(REGEX REPLACE "layout\\(set = 0, binding = ([0-9]+)\\)" "layout(binding = \\1)" text "${text}")

string(REPLACE "gl_VertexIndex" "gl_VertexID" text "${text}")

if(INPUT_FILE MATCHES "paint\\.frag$")
    # extra.w: the surface height in device pixels (set by PaintSurfaces).
    string(REPLACE "gl_FragCoord.xy" "vec2(gl_FragCoord.x, extra.w - gl_FragCoord.y)" text "${text}")
elseif(INPUT_FILE MATCHES "downsample\\.frag$")
    # extra.w: the source texture height in device pixels (set by PrepareDisplay).
    string(REPLACE "gl_FragCoord.xy" "vec2(gl_FragCoord.x, extra.w - gl_FragCoord.y)" text "${text}")
    string(REPLACE "texelFetch(source, base + ivec2(x, y), 0)"
        "texelFetch(source, ivec2(base.x + x, int(extra.w) - 1 - base.y - y), 0)" text "${text}")
elseif(INPUT_FILE MATCHES "present\\.frag$")
    # Every sampled row is textureHeight - 1 - (the logical row from the top); every sampled uv is
    # flipped in v. The sources are stored upside down in GL memory (see gl_renderer.c).
    string(REPLACE "texture(source, uv)" "texture(source, vec2(uv.x, 1.0 - uv.y))" text "${text}")
    string(REPLACE "texture(source, first + stride * vec2(x, y))"
        "texture(source, vec2((first + stride * vec2(x, y)).x, 1.0 - (first + stride * vec2(x, y)).y))"
        text "${text}")
    string(REPLACE "texture(source, (floor(texel) + f) / size)"
        "texture(source, vec2((floor(texel) + f).x / size.x, 1.0 - (floor(texel) + f).y / size.y))"
        text "${text}")
    string(REPLACE "texelFetch(source, at, 0)"
        "texelFetch(source, ivec2(at.x, textureSize(source, 0).y - 1 - at.y), 0)" text "${text}")
    string(REPLACE "texelFetch(source, ivec2(at.x, min(at.y + 1, hi.y)), 0)"
        "texelFetch(source, ivec2(at.x, textureSize(source, 0).y - 1 - min(at.y + 1, hi.y)), 0)"
        text "${text}")
    string(REPLACE "texture(source, mix(extra.xy, extra.zw, corner))"
        "texture(source, vec2(mix(extra.xy, extra.zw, corner).x, 1.0 - mix(extra.xy, extra.zw, corner).y))"
        text "${text}")
endif()

# Out as a C string literal, one line at a time. (Round-tripped through a temporary file because a
# CMake list would split the shaders' statements at their semicolons.)
get_filename_component(out_dir "${OUTPUT_FILE}" DIRECTORY)
file(MAKE_DIRECTORY "${out_dir}")
file(WRITE "${OUTPUT_FILE}.glsl" "${text}")
file(STRINGS "${OUTPUT_FILE}.glsl" lines)
file(REMOVE "${OUTPUT_FILE}.glsl")
set(content "")
foreach(line IN LISTS lines)
    string(REPLACE "\\" "\\\\" escaped "${line}")
    string(REPLACE "\"" "\\\"" escaped "${escaped}")
    string(APPEND content "    \"${escaped}\\n\"\n")
endforeach()

file(WRITE "${OUTPUT_FILE}"
    "/* Generated from ${INPUT_FILE} for the OpenGL renderer (tools/embed_shader.cmake). */\n"
    "static const char ${SYMBOL}[] =\n${content};\n")
