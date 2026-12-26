TeX-edit: TeX-editor.cpp utf8.h tex_tokens.h tex_commands.h tex_environments.h autocomplete.h shortcuts.h history.h editing.h search.h
	$(CXX) $(CXXFLAGS) -std=c++17 -Wall -Wextra -pedantic TeX-editor.cpp -o $@ -lutf8proc

.PHONY: test
test:
	python3 -B -m unittest discover -s tests -t . -v
