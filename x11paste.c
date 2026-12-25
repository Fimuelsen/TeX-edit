#include <stdio.h> // printf
#include <string.h> // strndup
#include <X11/Xlib.h>

// X11 reserves atom 31 for STRING, the fallback for older clipboard owners.
int XA_STRING = 31;

static Display * display;
static Window window;
static Atom UTF8;

// The clipboard owner supplies the text on request. Ask for the format
// named by atom and receive the reply in a property on our temporary window.
char * XPasteType(Atom atom) {
	XEvent event;
	int format;
	unsigned long N, size;
	char * data, * s = 0;
	Atom target,
		CLIPBOARD = XInternAtom(display, "CLIPBOARD", 0),
		XSEL_DATA = XInternAtom(display, "XSEL_DATA", 0);
	XConvertSelection(display, CLIPBOARD, atom, XSEL_DATA, window, CurrentTime);
	XSync(display, 0);
	XNextEvent(display, &event);

	switch(event.type) {
		case SelectionNotify:
		if(event.xselection.selection != CLIPBOARD) break;
		// A missing property means the owner declined this format.
		if(event.xselection.property) {
			XGetWindowProperty(event.xselection.display, event.xselection.requestor,
				event.xselection.property, 0L,(~0L), 0, AnyPropertyType, &target,
				&format, &size, &N,(unsigned char**)&data);
			if(target == UTF8 || target == (Atom)XA_STRING) {
				// Keep a copy that remains valid after editorPaste closes the display.
				s = strndup(data, size);
				XFree(data);
			}
			XDeleteProperty(event.xselection.display, event.xselection.requestor, event.xselection.property);
		}
	}
  return s;
}

// Prefer UTF-8. The caller frees the returned string with free() and
// handles NULL when neither text format is available.
char *XPaste() {
	char * c = 0;
	UTF8 = XInternAtom(display, "UTF8_STRING", True);
	if(UTF8 != None) c = XPasteType(UTF8);
	if(!c) c = XPasteType(XA_STRING);
	return c;
}

/*int main(int argc, char *argv[]) {
	display = XOpenDisplay(0);
	int N = DefaultScreen(display);
	window = XCreateSimpleWindow(display, RootWindow(display, N), 0, 0, 1, 1, 0,
		BlackPixel(display, N), WhitePixel(display, N)
	);
	printf("%s\n", XPaste());
}*/
