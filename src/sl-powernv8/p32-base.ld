/*
 * P13 payload: the address of the 32-bit part, included by ld.script (the 64-bit image places p32.bin
 * there) and by p32.ld (the 32-bit part is linked to run there). Inside the image skiboot runs in place
 * from 0x20000000, past the 64-bit part's code and data.
 */
P32_BASE = 0x20010000;
