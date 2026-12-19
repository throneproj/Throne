//go:build !linux

package mobile

import "os"

type RootTun struct{}

func NewRootTun(optionsJSON string) (*RootTun, error) {
	return nil, os.ErrInvalid
}

func (t *RootTun) Fd() int32 {
	return -1
}

func (t *RootTun) ReleaseFd() error {
	return os.ErrInvalid
}

func (t *RootTun) Name() string {
	return ""
}

func (t *RootTun) Update(optionsJSON string) error {
	return os.ErrInvalid
}

func (t *RootTun) Stop(keepBlock bool) error {
	return os.ErrInvalid
}

func RootCleanup() error {
	return os.ErrInvalid
}

func RootSetPortLock(optionsJSON string) error {
	return os.ErrInvalid
}

func RootControlTransparentSocket(fd int32, bindAddress string, bindPort int32) error {
	return os.ErrInvalid
}

func RootFindConnectionOwner(ipProtocol int32, sourceAddress string, sourcePort int32, destinationAddress string, destinationPort int32) (int32, error) {
	return -1, os.ErrInvalid
}

func RootProbe() string {
	return "{}"
}

func RootDumpState() string {
	return ""
}
