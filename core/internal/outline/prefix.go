package outline

import (
	"fmt"
	"strings"

	"golang.getoutline.org/sdk/transport/shadowsocks"
)

// maxPrefixRune is the highest Unicode code point that encodes as one raw
// prefix byte (U+0000..U+00FF).
const maxPrefixRune = rune(0x00FF)

// decodeOutlinePrefix converts a prefix string into raw bytes: every code
// point must fit in one byte (U+0000..U+00FF), producing byte(r).
func decodeOutlinePrefix(s string) ([]byte, error) {
	out := make([]byte, 0, len(s))
	for index, r := range s {
		if r > maxPrefixRune {
			return nil, fmt.Errorf("outline: prefix character U+%04X at index %d exceeds U+00FF", r, index)
		}
		out = append(out, byte(r))
	}
	return out, nil
}

// validatePrefixLength rejects prefixes too long for the cipher salt: a
// prefix salt generator needs at least 4 bytes of random salt entropy, so the
// prefix may be at most key.SaltSize()-4 bytes long.
func validatePrefixLength(prefix []byte, key *shadowsocks.EncryptionKey) error {
	maxPrefixLength := key.SaltSize() - 4
	if len(prefix) > maxPrefixLength {
		return fmt.Errorf("outline: prefix length %d exceeds max prefix length %d for salt size %d (4 bytes of salt entropy must remain)", len(prefix), maxPrefixLength, key.SaltSize())
	}
	return nil
}

// normalizeCipher lower-cases and trims a method name, mapping the empty
// method and the classic chacha20-poly1305 alias to the IETF name.
func normalizeCipher(method string) string {
	normalized := strings.ToLower(strings.TrimSpace(method))
	if normalized == "" || normalized == "chacha20-poly1305" {
		return "chacha20-ietf-poly1305"
	}
	return normalized
}
