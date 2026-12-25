include(FetchContent)

# Header-only image decoding/encoding and TrueType rasterization.
FetchContent_Declare(stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_TAG 21866938dc8288aec83f31bb02e655a0d3847cd7)
# Public-domain 8x8 glyphs, used only when no fonts are available at all.
FetchContent_Declare(font8x8
    GIT_REPOSITORY https://github.com/dhepper/font8x8.git
    GIT_TAG 8e279d2d864e79128e96188a6b9526cfa3fbfef9)
FetchContent_MakeAvailable(stb font8x8)

# Fallback fonts matching the game's own font sources: Bedrock's glyph_XX pages are GNU Unifont
# renders and its smooth font pages are generated from Noto Sans. Packs that ship font/ win.
if(JSONUI_BUILD_WEB_PREVIEW)
    set(jsonui_font_default OFF)
else()
    set(jsonui_font_default ON)
endif()
option(JSONUI_DOWNLOAD_FONTS "Download GNU Unifont and Noto Sans for native fallback fonts" ${jsonui_font_default})
set(JSONUI_FONT_DIR "${CMAKE_BINARY_DIR}/fonts" CACHE PATH "Directory receiving the fallback fonts")
if(JSONUI_DOWNLOAD_FONTS)
    set(unifont_version 15.1.01)
    FetchContent_Declare(unifont
        URL https://ftp.gnu.org/gnu/unifont/unifont-${unifont_version}/unifont-${unifont_version}.tar.gz
            http://archive.ubuntu.com/ubuntu/pool/universe/u/unifont/unifont_${unifont_version}.orig.tar.gz
        URL_HASH SHA256=e15f4209a2f7937951681f4522b21a4deb9fb36220c82f8b8cb66e2b1466cdb7
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_MakeAvailable(unifont)
    file(MAKE_DIRECTORY "${JSONUI_FONT_DIR}")
    file(COPY_FILE "${unifont_SOURCE_DIR}/font/precompiled/unifont-${unifont_version}.hex"
        "${JSONUI_FONT_DIR}/unifont.hex" ONLY_IF_DIFFERENT)
    file(COPY_FILE "${unifont_SOURCE_DIR}/OFL-1.1.txt" "${JSONUI_FONT_DIR}/LICENSE-Unifont.txt" ONLY_IF_DIFFERENT)

    set(google_fonts https://raw.githubusercontent.com/google/fonts/99c71a05dd6b9e1224bd42d3ecef52ad91f72f65/ofl/notosans)
    foreach(entry "NotoSans%5Bwdth%2Cwght%5D.ttf|NotoSans.ttf|bfb7bb691513f12e734dc346c03a03f784912432d7e3fa8e56efcf906fe86b3d"
                  "OFL.txt|LICENSE-NotoSans.txt|cee9892f9f0cc8fe882c9e9537ee6a89621d86ee7ceaf70b02e2b2b1c25c061a")
        string(REPLACE "|" ";" parts "${entry}")
        list(GET parts 0 remote)
        list(GET parts 1 local)
        list(GET parts 2 hash)
        if(NOT EXISTS "${JSONUI_FONT_DIR}/${local}")
            # EXPECTED_HASH would stop the configure when a download is refused, so compare it afterwards.
            foreach(pause IN ITEMS 5 20 0)
                file(DOWNLOAD "${google_fonts}/${remote}" "${JSONUI_FONT_DIR}/${local}" TLS_VERIFY ON STATUS status)
                list(GET status 0 code)
                if(code EQUAL 0 OR pause EQUAL 0)
                    break()
                endif()
                execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep ${pause})
            endforeach()
            file(SHA256 "${JSONUI_FONT_DIR}/${local}" have)
            if(NOT code EQUAL 0 OR NOT have STREQUAL hash)
                file(REMOVE "${JSONUI_FONT_DIR}/${local}")
                message(WARNING "jsonui: could not download ${remote}; the smooth font falls back to bitmap glyphs")
            endif()
        endif()
    endforeach()
endif()

# The font8x8 headers declare mutable `char` arrays whose 0x80+ values do not narrow cleanly in
# C++; regenerate them as constexpr std::uint8_t tables.
set(JSONUI_GENERATED_DIR "${CMAKE_BINARY_DIR}/generated")
set(font8x8_out "${JSONUI_GENERATED_DIR}/jsonui/font8x8.hpp")
set(font8x8_text "// Generated from https://github.com/dhepper/font8x8 (public domain). Bit 0 is the leftmost pixel.\n#pragma once\n#include <cstdint>\nnamespace jsonui::font8x8 {\n")
foreach(entry "basic|0x0000" "ext_latin|0x00A0" "sga|0xE541")
    string(REPLACE "|" ";" parts "${entry}")
    list(GET parts 0 name)
    list(GET parts 1 first)
    file(READ "${font8x8_SOURCE_DIR}/font8x8_${name}.h" source)
    string(REGEX MATCHALL "\\{[ \t]*0x[0-9A-Fa-f][0-9A-Fa-f][^}]*\\}" rows "${source}")
    list(LENGTH rows count)
    string(APPEND font8x8_text "inline constexpr char32_t ${name}_first = ${first};\ninline constexpr std::uint8_t ${name}[${count}][8] = {\n")
    foreach(row IN LISTS rows)
        string(APPEND font8x8_text "    ${row},\n")
    endforeach()
    string(APPEND font8x8_text "};\n")
endforeach()
string(APPEND font8x8_text "}\n")
file(CONFIGURE OUTPUT "${font8x8_out}" CONTENT "${font8x8_text}" @ONLY)

# QR Code generator by Project Nayuki (MIT), for qr_code_renderer.
FetchContent_Declare(qrcodegen
    GIT_REPOSITORY https://github.com/nayuki/QR-Code-generator.git
    GIT_TAG 9a217d443937f60cc56c1458c39a211d7f2d3af5)
FetchContent_MakeAvailable(qrcodegen)
