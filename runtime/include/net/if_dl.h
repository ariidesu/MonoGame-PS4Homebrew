// PS4: FreeBSD's net/if_dl.h (link-level socket address), missing from OpenOrbis.
#ifndef MGPS4_NET_IF_DL_H
#define MGPS4_NET_IF_DL_H
struct sockaddr_dl {
	unsigned char sdl_len;
	unsigned char sdl_family;
	unsigned short sdl_index;
	unsigned char sdl_type;
	unsigned char sdl_nlen;
	unsigned char sdl_alen;
	unsigned char sdl_slen;
	char sdl_data[46];
};
#define LLADDR(s) ((char *)((s)->sdl_data + (s)->sdl_nlen))
#endif
