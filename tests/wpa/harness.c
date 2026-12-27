#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wpa.h"
void random_bytes(void *b, size_t n) { memset(b, 0x5a, n); } /* fixed SNonce */
static size_t rd(const char *p, uint8_t *b) { FILE *f = fopen(p, "rb"); size_t n = fread(b, 1, 4096, f); fclose(f); return n; }
static void wr(const char *p, const uint8_t *b, size_t n) { FILE *f = fopen(p, "wb"); fwrite(b, 1, n, f); fclose(f); }
int main(int argc, char **argv)
{
	/* argv: pass ssid aa spa dir */
	uint8_t aa[6], spa[6], pmk[32];
	for (int i = 0; i < 6; i++) { sscanf(argv[3] + 2 * i, "%2hhx", &aa[i]); sscanf(argv[4] + 2 * i, "%2hhx", &spa[i]); }
	wpa_pmk(argv[1], (const uint8_t *)argv[2], strlen(argv[2]), pmk);
	wr("pmk.bin", pmk, 32);
	struct wpa w; wpa_start(&w, pmk, aa, spa);
	uint8_t in[4096], out[400]; size_t rl;
	size_t n = rd("m1.bin", in);
	unsigned ev = wpa_eapol(&w, in, n, out, &rl);
	printf("m1 ev=%u reply=%zu\n", ev, rl); wr("m2.bin", out, rl);
	n = rd("m3.bin", in);
	ev = wpa_eapol(&w, in, n, out, &rl);
	printf("m3 ev=%u reply=%zu gtk=%d id=%d\n", ev, rl, w.have_gtk, w.gtk_id); wr("m4.bin", out, rl);
	wr("tk.bin", w.ptk + 32, 16); wr("gtk.bin", w.gtk_raw, 16);
	n = rd("g1.bin", in);
	ev = wpa_eapol(&w, in, n, out, &rl);
	printf("g1 ev=%u reply=%zu\n", ev, rl); wr("g2.bin", out, rl);
	/* CCMP: decrypt a frame the AP made (hdr.bin, enc.bin), encrypt one (plain.bin) */
	uint8_t hdr[32], enc[2000], plain[2000];
	size_t hl = rd("hdr.bin", hdr), el = rd("enc.bin", enc);
	int pl = ccmp_decrypt(&w, hdr, hl, enc, el, plain);
	printf("ccmp decrypt -> %d\n", pl); if (pl > 0) wr("dec.bin", plain, (size_t)pl);
	int again = ccmp_decrypt(&w, hdr, hl, enc, el, plain);
	printf("ccmp replay -> %d\n", again);
	hl = rd("ghdr.bin", hdr); el = rd("genc.bin", enc);
	pl = ccmp_decrypt(&w, hdr, hl, enc, el, plain);
	printf("ccmp group decrypt -> %d\n", pl); if (pl > 0) wr("gdec.bin", plain, (size_t)pl);
	uint8_t th[32], tb[2000]; size_t thl = rd("thdr.bin", th), tbl = rd("tbody.bin", tb);
	size_t m = ccmp_encrypt(&w, th, thl, tb, tbl, enc);
	wr("tenc.bin", enc, m);
	printf("ccmp encrypt -> %zu\n", m);
	return 0;
}
