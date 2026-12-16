// Package db implements the four-engine metadata store (SQLite, MySQL, PostgreSQL, Oracle).
package db

import (
	"crypto/rand"
	"encoding/binary"
	"fmt"
	"time"
)

// NewUUIDv7 generates an RFC 9562 time-ordered 36-character UUIDv7 string.
func NewUUIDv7() string {
	var b [16]byte
	ms := uint64(time.Now().UnixMilli())
	// 48-bit big-endian unix timestamp in milliseconds.
	b[0] = byte(ms >> 40)
	b[1] = byte(ms >> 32)
	b[2] = byte(ms >> 24)
	b[3] = byte(ms >> 16)
	b[4] = byte(ms >> 8)
	b[5] = byte(ms)

	var rnd [10]byte
	_, _ = rand.Read(rnd[:])
	copy(b[6:], rnd[:])

	// Version 7 (0111) in high nibble of byte 6.
	b[6] = (b[6] & 0x0f) | 0x70
	// Variant RFC 4122/9562 (10xx) in high 2 bits of byte 8.
	b[8] = (b[8] & 0x3f) | 0x80

	return fmt.Sprintf("%08x-%04x-%04x-%04x-%012x",
		binary.BigEndian.Uint32(b[0:4]),
		binary.BigEndian.Uint16(b[4:6]),
		binary.BigEndian.Uint16(b[6:8]),
		binary.BigEndian.Uint16(b[8:10]),
		b[10:16],
	)
}
