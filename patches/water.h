// What water_polys of guest/fastlibc.c gets from goldsrc_water.c: addresses in the
// game and in the GL queue. Both sides of the bridge read this, so it is all 32 bits.
struct water {
	unsigned time, turbsin;		// cl.time, a double, and the table of 256 floats
	unsigned stack_lo, stack_hi, active, write, end, corner, last_corner, opcode;	// struct gl_wall_queue
};
enum { WATER_CORNERS = 64 };		// the most a polygon has here
