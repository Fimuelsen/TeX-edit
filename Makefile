CC = gcc
TeX-edit: TeX-editor.cpp x11paste.c utf8.h
	$(CC) TeX-editor.cpp -o TeX-edit -Wall -Wextra -pedantic -lX11 -lutf8proc

.PHONY: test
test:
	python3 -B -m unittest discover -s tests -t . -v
