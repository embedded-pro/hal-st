# Fails when BINARY holds a FUS image footer magic number at a 4-byte-aligned offset (AN5185 table 20).
# FUS scans all user flash for these words; a copy in the application makes each install fail.
# Usage: cmake -DBINARY=<file.bin> -P CheckNoFooterMagic.cmake

if (NOT BINARY)
    message(FATAL_ERROR "Set BINARY to the application binary")
endif()

file(READ "${BINARY}" content HEX)
string(REGEX MATCHALL "........" words "${content}")

set(magics
    "91293723" # wireless stack, footer type 1
    "998b0cb1" # wireless stack, footer type 2
    "21922732" # FUS
    "5e2ca1d3" # ST signature
    "4a1db5e2" # customer signature
    "11987642" # other firmware
    "41677a92" # safeboot
)

foreach(magic IN LISTS magics)
    list(FIND words "${magic}" index)
    if (NOT index EQUAL -1)
        math(EXPR offset "${index} * 4" OUTPUT_FORMAT HEXADECIMAL)
        message(FATAL_ERROR "${BINARY}: FUS footer magic (little-endian ${magic}) at offset ${offset}")
    endif()
endforeach()
