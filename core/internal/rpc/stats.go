package rpc

import (
	"context"
	"log"

	"ThroneCore/gen"

	"github.com/sagernet/sing-box/adapter"
	"github.com/sagernet/sing-box/common/trafficcontrol"
	E "github.com/sagernet/sing/common/exceptions"
	"github.com/sagernet/sing/service"
)

func (s *server) QueryStats(ctx context.Context, in *gen.EmptyReq) (out *gen.QueryStatsResp, err error) {
	out = &gen.QueryStatsResp{}
	out.Ups = make(map[string]int64)
	out.Downs = make(map[string]int64)
	if box := currentBox(); box != nil {
		trafficManager := service.PtrFromContext[trafficcontrol.Manager](box.Context())
		if trafficManager != nil {
			outbounds := service.FromContext[adapter.OutboundManager](box.Context())
			if outbounds == nil {
				log.Println("Failed to get outbound manager")
				err = E.New("nil outbound manager")
				return
			}
			// Auto selectors hold thousands of outbounds and the app asks twice a second, so idle ones are left out.
			for _, ob := range outbounds.Outbounds() {
				tag := ob.Tag()
				if up, down := trafficManager.TotalOutbound(tag); up != 0 || down != 0 {
					out.Ups[tag], out.Downs[tag] = up, down
				}
			}
		}
	}
	return
}
