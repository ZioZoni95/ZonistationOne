# A binary file as a C array, in the layout `xxd -i -n SYM` writes — the form
# renderer_vk.c includes on the desktop, where the Makefile runs xxd itself:
#   unsigned char SYM[] = { 0x03, 0x02, ... };
#   unsigned int SYM_len = N;
# Run as: cmake -DIN=<file> -DOUT=<header> -DSYM=<name> -P bin2h.cmake
file(READ "${IN}" hex HEX)
string(LENGTH "${hex}" n)
math(EXPR len "${n} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1, " body "${hex}")
file(WRITE "${OUT}.tmp"
     "unsigned char ${SYM}[] = {\n${body}\n};\nunsigned int ${SYM}_len = ${len};\n")
file(RENAME "${OUT}.tmp" "${OUT}")
