package outline

// Exports internal helpers for the external outline_test package.
var (
	DecodeOutlinePrefixForTest = decodeOutlinePrefix
	EncodeSocksAddrForTest     = encodeSocksAddr
	DecodeSocksAddrForTest     = decodeSocksAddr
)
