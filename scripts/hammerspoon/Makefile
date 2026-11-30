.PHONY: all clean

all: right_drag_scroll.so

right_drag_scroll.so: right_drag_scroll.c
	clang -bundle -undefined dynamic_lookup \
		-arch arm64 -arch x86_64 \
		-framework ApplicationServices \
		-o $@ $<
	codesign --force --sign - $@

clean:
	rm -f right_drag_scroll.so
