int ps4_main(void);

// The PS4 loader does not run .init_array; the link defines these from the section layout.
extern void (*ps4_init_start[])(void);
extern void (*ps4_init_end[])(void);

int main(void)
{
	for (void (**constructor)(void) = ps4_init_start; constructor < ps4_init_end; constructor++)
		(*constructor)();
	return ps4_main();
}
