CC = gcc
TeX-edit: TeX-editor.cpp utf8.h
	$(CC) TeX-editor.cpp -o TeX-edit -Wall -Wextra -pedantic -lutf8proc

.PHONY: test
test:
	python3 -B -m unittest discover -s tests -t . -v
