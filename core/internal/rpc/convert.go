package rpc

func To[T any](v T) *T {
	return &v
}

func errorText(err error) string {
	if err == nil {
		return ""
	}
	return err.Error()
}
