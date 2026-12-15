echo "без md и .c файлами (программами и документацией)"

find . -type f \( \
        -name "*.cpp" -o -name "*.h" -o -name "*.S" -o \
        -name "*.rs" \
        -name "*.sh" -o -name "Makefile" \
      \) -not -path "*/target/*" \
        -not -path "*/build/*" \
        -not -path "*/.git/*" -print0 |
      xargs -0 wc -lc |
      awk 'END {
    print "Файлов: " NR-1
    print "Строк: " $1
    print "Символов: " $2
    print "Байт: " $2
  }'
  printf 'Билд: '
  cat .build-number

echo "с md с c файлами (программами и документацией)"

find . -type f \( \
        -name "*.cpp" -o -name "*.h" -o -name "*.S" -o \
        -name "*.rs" -o -name "*.md" -o -name "*.c" -o \
        -name "*.sh" -o -name "Makefile" \
      \) -not -path "*/target/*" \
        -not -path "*/build/*" \
        -not -path "*/.git/*" -print0 |
      xargs -0 wc -lc |
      awk 'END {
    print "Файлов: " NR-1
    print "Строк: " $1
    print "Символов: " $2
    print "Байт: " $2
  }'
  printf 'Билд: '
  cat .build-number
