# cmake -DIN=<file> -DOUT=<cpp> -DNAME=<symbol> -P Embed.cmake
# Writes `extern "C" const unsigned char NAME[]` and `NAME_size`.
file(READ ${IN} hex HEX)
string(LENGTH "${hex}" n)
math(EXPR bytes "${n} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," body "${hex}")
file(WRITE ${OUT} "#include <cstddef>\nextern \"C\" const unsigned char ${NAME}[] = {\n${body}\n};\nextern \"C\" const std::size_t ${NAME}_size = ${bytes};\n")
