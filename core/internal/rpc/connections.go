package rpc

import (
	"context"
	"errors"
	"os"
	"strings"

	"ThroneCore/gen"

	"github.com/gofrs/uuid/v5"
	"github.com/sagernet/sing-box/common/trafficcontrol"
	N "github.com/sagernet/sing/common/network"
	"github.com/sagernet/sing/service"
)

func connMetaToProto(c *trafficcontrol.TrackerMetadata, ruleItem string) *gen.ConnectionMetaData {
	process := ""
	processPath := ""
	if c.Metadata.ProcessInfo != nil {
		if len(c.Metadata.ProcessInfo.ProcessPaths) > 0 {
			processPath = c.Metadata.ProcessInfo.ProcessPaths[0]
		}
		spl := strings.Split(processPath, string(os.PathSeparator))
		process = spl[len(spl)-1]
	}
	var closedAt int64
	if !c.ClosedAt.IsZero() {
		closedAt = c.ClosedAt.UnixMilli()
	}
	source := ""
	if c.Metadata.Source.IsValid() {
		source = c.Metadata.Source.String()
	}
	rule := ""
	if c.Rule != nil {
		rule = c.Rule.String()
	}
	return &gen.ConnectionMetaData{
		Id:          To(c.ID.String()),
		CreatedAt:   To(c.CreatedAt.UnixMilli()),
		Upload:      To(c.Upload.Load()),
		Download:    To(c.Download.Load()),
		Outbound:    To(c.Outbound),
		Network:     To(c.Metadata.Network),
		Dest:        To(c.Metadata.Destination.String()),
		Protocol:    To(c.Metadata.Protocol),
		Domain:      To(c.Metadata.Domain),
		Process:     To(process),
		ProcessPath: To(processPath),
		Chain:       c.Chain,
		ClosedAt:    To(closedAt),
		Source:      To(source),
		Rule:        To(rule),
		RuleItem:    To(ruleItem),
	}
}

// Non-draining: asking again with the same cursor reports the same closed connections while the core keeps them.
func (s *server) QueryConnections(ctx context.Context, in *gen.QueryConnectionsReq) (*gen.QueryConnectionsResp, error) {
	box, history := currentConnections()
	if box == nil {
		return &gen.QueryConnectionsResp{ClosedSeq: To(closedSeq.Load())}, nil
	}
	tm := service.PtrFromContext[trafficcontrol.Manager](box.Context())
	if tm == nil {
		return &gen.QueryConnectionsResp{}, errors.New("no traffic manager found")
	}

	// Closed before live: the manager drops a connection from its live set before it reports the close.
	var recentlyClosed []*trafficcontrol.TrackerMetadata
	seq := closedSeq.Load()
	if history != nil {
		recentlyClosed, seq = history.after(in.GetClosedAfter())
	}

	connRules.begin(box)
	defer connRules.end()
	closed := make([]*gen.ConnectionMetaData, 0, len(recentlyClosed))
	for _, c := range recentlyClosed {
		closed = append(closed, connMetaToProto(c, connRules.matched(c)))
	}
	active := make([]*gen.ConnectionMetaData, 0)
	for _, c := range tm.Connections() {
		active = append(active, connMetaToProto(c, connRules.matched(c)))
	}
	return &gen.QueryConnectionsResp{Active: active, Closed: closed, ClosedSeq: To(seq)}, nil
}

func (s *server) QueryConnectionCount(ctx context.Context, in *gen.EmptyReq) (*gen.QueryConnectionCountResp, error) {
	box := currentBox()
	if box == nil {
		return &gen.QueryConnectionCountResp{}, nil
	}
	tm := service.PtrFromContext[trafficcontrol.Manager](box.Context())
	if tm == nil {
		return &gen.QueryConnectionCountResp{}, errors.New("no traffic manager found")
	}
	var tcp, udp int32
	for _, c := range tm.Connections() {
		switch c.Metadata.Network {
		case N.NetworkTCP:
			tcp++
		case N.NetworkUDP:
			udp++
		}
	}
	return &gen.QueryConnectionCountResp{Tcp: To(tcp), Udp: To(udp)}, nil
}

// Ids that already closed are a silent no-op: the client's table is always a poll behind.
func (s *server) CloseConnections(ctx context.Context, in *gen.CloseConnectionsRequest) (*gen.CloseConnectionsResponse, error) {
	if len(in.Ids) == 0 {
		return &gen.CloseConnectionsResponse{Closed: To(int32(0))}, nil
	}
	box := currentBox()
	if box == nil {
		return &gen.CloseConnectionsResponse{Error: To("no instance is running")}, nil
	}
	tm := service.PtrFromContext[trafficcontrol.Manager](box.Context())
	if tm == nil {
		return &gen.CloseConnectionsResponse{Error: To("no traffic manager found")}, nil
	}

	var closed int32
	for _, raw := range in.Ids {
		id, err := uuid.FromString(raw)
		if err != nil {
			continue
		}
		tracker := tm.Connection(id)
		if tracker == nil {
			continue
		}
		tracker.Close() //nolint:errcheck — the tracker leaves the manager either way
		closed++
	}
	return &gen.CloseConnectionsResponse{Closed: To(closed)}, nil
}
