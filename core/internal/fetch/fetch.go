// Package fetch makes HTTP requests for Throne's own downloads when Qt's TLS cannot.
package fetch

import (
	"context"
	"crypto/tls"
	"errors"
	"io"
	"net"
	"net/http"
	"net/http/cookiejar"
	"net/url"
	"time"

	E "github.com/sagernet/sing/common/exceptions"
)

const (
	dialTimeout        = 10 * time.Second
	headerTimeout      = 30 * time.Second
	defaultIdleTimeout = 10 * time.Second
	maxRedirects       = 20
)

type Options struct {
	URL       string
	Proxy     string // "http://[user:pass@]host:port"; empty = direct
	Header    http.Header
	Insecure  bool
	HTTP1Only bool
	// "1.2" or "1.3"; empty = 1.2 and newer.
	TLSVersion string
	// The longest pause in the body; 0 = 10 s.
	IdleTimeout time.Duration
}

// Open returns once the headers are in. The body must be closed; it fails when ctx ends or the server stalls.
// Errors leave out the URL: a subscription's is a secret, and Throne logs them.
func Open(ctx context.Context, options Options) (*http.Response, error) {
	client, transport, err := newClient(options)
	if err != nil {
		return nil, err
	}
	ctx, cancel := context.WithCancelCause(ctx)
	request, err := http.NewRequestWithContext(ctx, http.MethodGet, options.URL, nil)
	if err != nil {
		cancel(nil)
		return nil, E.New("invalid URL")
	}
	if !webScheme(request.URL) {
		cancel(nil)
		return nil, E.New("not an http or https URL")
	}
	if options.Header != nil {
		request.Header = options.Header
	}

	deadline := time.AfterFunc(headerTimeout, func() { cancel(E.New("the server did not answer in ", headerTimeout)) })
	response, err := client.Do(request)
	deadline.Stop()
	if err != nil {
		err = causeOf(ctx, err)
		cancel(nil)
		transport.CloseIdleConnections()
		return nil, err
	}
	idleTimeout := options.IdleTimeout
	if idleTimeout <= 0 {
		idleTimeout = defaultIdleTimeout
	}
	idle := time.AfterFunc(idleTimeout, func() { cancel(E.New("no data arrived for ", idleTimeout)) })
	idle.Stop()
	response.Body = &body{response.Body, ctx, cancel, transport, idle, idleTimeout}
	return response, nil
}

func newClient(options Options) (*http.Client, *http.Transport, error) {
	tlsConfig := &tls.Config{InsecureSkipVerify: options.Insecure}
	switch options.TLSVersion {
	case "":
	case "1.2":
		tlsConfig.MinVersion, tlsConfig.MaxVersion = tls.VersionTLS12, tls.VersionTLS12
	case "1.3":
		tlsConfig.MinVersion = tls.VersionTLS13
	default:
		return nil, nil, E.New("unknown TLS version: ", options.TLSVersion)
	}
	transport := &http.Transport{
		DialContext:       (&net.Dialer{Timeout: dialTimeout}).DialContext,
		TLSClientConfig:   tlsConfig,
		ForceAttemptHTTP2: !options.HTTP1Only,
		IdleConnTimeout:   5 * time.Second,
	}
	if options.Proxy != "" {
		proxyURL, err := url.Parse(options.Proxy)
		if err != nil {
			return nil, nil, E.New("invalid proxy URL")
		}
		transport.Proxy = http.ProxyURL(proxyURL)
	}
	jar, err := cookiejar.New(nil)
	if err != nil {
		return nil, nil, err
	}
	return &http.Client{Transport: transport, Jar: jar, CheckRedirect: checkRedirect}, transport, nil
}

// Qt's NoLessSafeRedirectPolicy. Like Qt, it does not send the next host the URL it came from.
func checkRedirect(request *http.Request, via []*http.Request) error {
	request.Header.Del("Referer")
	if !webScheme(request.URL) || (request.URL.Scheme != "https" && via[len(via)-1].URL.Scheme == "https") {
		return E.New("redirected to an insecure URL")
	}
	if len(via) > maxRedirects {
		return E.New("too many redirects")
	}
	return nil
}

func webScheme(u *url.URL) bool {
	return u.Scheme == "https" || u.Scheme == "http"
}

// causeOf prefers the reason ctx was cancelled for, and drops the URL net/http puts into its errors.
func causeOf(ctx context.Context, err error) error {
	if cause := context.Cause(ctx); cause != nil {
		return cause
	}
	var urlError *url.Error
	if errors.As(err, &urlError) {
		return urlError.Err
	}
	return err
}

type body struct {
	io.ReadCloser
	ctx         context.Context
	cancel      context.CancelCauseFunc
	transport   *http.Transport
	idle        *time.Timer
	idleTimeout time.Duration
}

// The timer runs only here, so a slow consumer does not count as a stalled server.
func (b *body) Read(p []byte) (int, error) {
	b.idle.Reset(b.idleTimeout)
	n, err := b.ReadCloser.Read(p)
	b.idle.Stop()
	if err != nil && err != io.EOF {
		err = causeOf(b.ctx, err)
	}
	return n, err
}

func (b *body) Close() error {
	err := b.ReadCloser.Close()
	b.cancel(nil)
	b.transport.CloseIdleConnections()
	return err
}
