//go:build !linux

// Ported from sing-box experimental/libbox/redirect_stub.go.

package mobile

import (
	"os"

	"github.com/sagernet/sing-box/adapter"
)

func (w *platformInterfaceWrapper) CreateAutoRedirect(options adapter.AutoRedirectOptions) (adapter.AutoRedirectSession, error) {
	return nil, os.ErrInvalid
}

func NewAutoRedirectService(options []byte, handler AutoRedirectHandler) (AutoRedirectSession, error) {
	return nil, os.ErrInvalid
}
