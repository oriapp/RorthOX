#ifndef IO_H
#define IO_H

#ifdef __cplusplus
extern "C" {
#endif

unsigned char insb(unsigned short port);
unsigned short insw(unsigned short port);


void outb(unsigned short port, unsigned char val);
void outw(unsigned short port, unsigned short val);
void insw_string(unsigned short port, void *buf, unsigned int words);
void outsw_string(unsigned short port, const void *buf, unsigned int words);

#ifdef __cplusplus
}
#endif

#endif // !IO_H