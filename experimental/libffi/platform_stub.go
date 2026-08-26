package main

import (
	"errors"
	"net"
	"sync"
	"time"

	"github.com/sagernet/sing-box/experimental/libbox"
	"github.com/sagernet/sing/common/control"
)

// linux IFF_* values expected by libbox linkFlags()
const (
	iffUp           = 1 << 0
	iffBroadcast    = 1 << 1
	iffLoopback     = 1 << 3
	iffPointToPoint = 1 << 4
	iffMulticast    = 1 << 12
)

var _ libbox.PlatformInterface = (*headlessPlatform)(nil)

type headlessPlatform struct {
	access      sync.Mutex
	finder      *control.DefaultInterfaceFinder
	monitorDone chan struct{}
}

func newHeadlessPlatform() *headlessPlatform {
	finder := control.NewDefaultInterfaceFinder()
	finder.Update()
	return &headlessPlatform{finder: finder}
}

func (p *headlessPlatform) LocalDNSTransport() libbox.LocalDNSTransport {
	return nil
}

func (p *headlessPlatform) UsePlatformAutoDetectInterfaceControl() bool {
	return false
}

func (p *headlessPlatform) AutoDetectInterfaceControl(fd int32) error {
	return nil
}

func (p *headlessPlatform) OpenTun(options libbox.TunOptions) (int32, error) {
	return -1, errors.New("tun is not supported in the sing-box FFI build")
}

func (p *headlessPlatform) UseProcFS() bool {
	return true
}

func (p *headlessPlatform) FindConnectionOwner(ipProtocol int32, sourceAddress string, sourcePort int32, destinationAddress string, destinationPort int32) (*libbox.ConnectionOwner, error) {
	return nil, errors.New("connection owner lookup is not supported")
}

func (p *headlessPlatform) StartDefaultInterfaceMonitor(listener libbox.InterfaceUpdateListener) error {
	p.access.Lock()
	defer p.access.Unlock()
	if p.monitorDone != nil {
		return errors.New("interface monitor already started")
	}
	done := make(chan struct{})
	p.monitorDone = done
	go p.monitorLoop(listener, done)
	return nil
}

func (p *headlessPlatform) CloseDefaultInterfaceMonitor(listener libbox.InterfaceUpdateListener) error {
	p.access.Lock()
	defer p.access.Unlock()
	if p.monitorDone == nil {
		return nil
	}
	close(p.monitorDone)
	p.monitorDone = nil
	return nil
}

func (p *headlessPlatform) monitorLoop(listener libbox.InterfaceUpdateListener, done chan struct{}) {
	ticker := time.NewTicker(3 * time.Second)
	defer ticker.Stop()
	var lastIndex int
	for {
		p.finder.Update()
		if defaultInterface := p.defaultInterface(); defaultInterface != nil && defaultInterface.Index != lastIndex {
			lastIndex = defaultInterface.Index
			listener.UpdateDefaultInterface(defaultInterface.Name, int32(defaultInterface.Index), false, false)
		}
		select {
		case <-done:
			return
		case <-ticker.C:
		}
	}
}

// defaultInterface resolves the outbound interface without sending packets,
// using the local address selected by the kernel routing table.
func (p *headlessPlatform) defaultInterface() *control.Interface {
	conn, err := net.Dial("udp4", "8.8.8.8:80")
	if err != nil {
		conn, err = net.Dial("udp6", "[2001:4860:4860::8888]:80")
		if err != nil {
			return nil
		}
	}
	defer conn.Close()
	localAddr, isUDPAddr := conn.LocalAddr().(*net.UDPAddr)
	if !isUDPAddr {
		return nil
	}
	defaultInterface, err := p.finder.ByAddr(localAddr.AddrPort().Addr())
	if err != nil {
		return nil
	}
	return defaultInterface
}

func (p *headlessPlatform) GetInterfaces() (libbox.NetworkInterfaceIterator, error) {
	err := p.finder.Update()
	if err != nil {
		return nil, err
	}
	var networkInterfaces []*libbox.NetworkInterface
	for _, netInterface := range p.finder.Interfaces() {
		var addresses []string
		for _, address := range netInterface.Addresses {
			addresses = append(addresses, address.String())
		}
		networkInterfaces = append(networkInterfaces, &libbox.NetworkInterface{
			Index:     int32(netInterface.Index),
			MTU:       int32(netInterface.MTU),
			Name:      netInterface.Name,
			Addresses: newFFIStringIterator(addresses),
			Flags:     convertFlags(netInterface.Flags),
			Type:      libbox.InterfaceTypeOther,
		})
	}
	return newFFINetworkInterfaceIterator(networkInterfaces), nil
}

func convertFlags(flags net.Flags) int32 {
	var value int32
	if flags&net.FlagUp != 0 {
		value |= iffUp
	}
	if flags&net.FlagBroadcast != 0 {
		value |= iffBroadcast
	}
	if flags&net.FlagLoopback != 0 {
		value |= iffLoopback
	}
	if flags&net.FlagPointToPoint != 0 {
		value |= iffPointToPoint
	}
	if flags&net.FlagMulticast != 0 {
		value |= iffMulticast
	}
	return value
}

func (p *headlessPlatform) UnderNetworkExtension() bool {
	return false
}

func (p *headlessPlatform) IncludeAllNetworks() bool {
	return false
}

func (p *headlessPlatform) ReadWIFIState() *libbox.WIFIState {
	return nil
}

func (p *headlessPlatform) SystemCertificates() libbox.StringIterator {
	return newFFIStringIterator(nil)
}

func (p *headlessPlatform) ClearDNSCache() {
}

func (p *headlessPlatform) SendNotification(notification *libbox.Notification) error {
	return nil
}

type ffiStringIterator struct {
	values []string
}

func newFFIStringIterator(values []string) *ffiStringIterator {
	return &ffiStringIterator{values: values}
}

func (i *ffiStringIterator) Len() int32 {
	return int32(len(i.values))
}

func (i *ffiStringIterator) HasNext() bool {
	return len(i.values) > 0
}

func (i *ffiStringIterator) Next() string {
	if len(i.values) == 0 {
		return ""
	}
	value := i.values[0]
	i.values = i.values[1:]
	return value
}

type ffiNetworkInterfaceIterator struct {
	values []*libbox.NetworkInterface
}

func newFFINetworkInterfaceIterator(values []*libbox.NetworkInterface) *ffiNetworkInterfaceIterator {
	return &ffiNetworkInterfaceIterator{values: values}
}

func (i *ffiNetworkInterfaceIterator) HasNext() bool {
	return len(i.values) > 0
}

func (i *ffiNetworkInterfaceIterator) Next() *libbox.NetworkInterface {
	if len(i.values) == 0 {
		return nil
	}
	value := i.values[0]
	i.values = i.values[1:]
	return value
}
