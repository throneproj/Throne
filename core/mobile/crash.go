package mobile

import (
	"os"
	"runtime/debug"

	E "github.com/sagernet/sing/common/exceptions"
)

// SetCrashOutput copies the Go runtime's fatal panic output to path, truncating it. Logcat alone loses the head of a
// long goroutine dump on devices with a small log buffer.
func SetCrashOutput(path string) error {
	file, err := os.OpenFile(path, os.O_WRONLY|os.O_CREATE|os.O_TRUNC, 0o644)
	if err != nil {
		return E.Cause(err, "open crash output")
	}
	defer file.Close()
	return debug.SetCrashOutput(file, debug.CrashOptions{})
}
