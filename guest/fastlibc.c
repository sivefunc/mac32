// Leaf libc routines run as guest code, avoiding ~130 ns of bridge crossing per
// call. They must stay position independent, call nothing and touch no data:
// tools/gen-fastlibc.py extracts their machine code into src/fastlibc.h
// because Apple's linker can no longer produce i386 images.
int mac32_fast_strncasecmp(const char *a, const char *b, unsigned long n)
{
	while (n--) {
		unsigned x = (unsigned char)*a++, y = (unsigned char)*b++;
		if (x - 'A' < 26u) x += 32;
		if (y - 'A' < 26u) y += 32;
		if (x != y) return (int)x - (int)y;
		if (!x) return 0;
	}
	return 0;
}

int mac32_fast_strcasecmp(const char *a, const char *b)
{
	for (;;) {
		unsigned x = (unsigned char)*a++, y = (unsigned char)*b++;
		if (x - 'A' < 26u) x += 32;
		if (y - 'A' < 26u) y += 32;
		if (x != y) return (int)x - (int)y;
		if (!x) return 0;
	}
}
