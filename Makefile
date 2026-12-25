CC = gcc
TeX-edit: TeX-editor.cpp
	$(CC) TeX-editor.cpp -o TeX-edit -Wall -Wextra -pedantic -lX11

.PHONY: test
test:
	python3 -B -m unittest discover -s tests -t . -v
