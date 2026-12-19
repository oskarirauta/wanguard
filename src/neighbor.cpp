#include "neighbor.hpp"

#include <arpa/inet.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <iomanip>
#include <net/if.h>
#include <netinet/in.h>
#include <linux/neighbour.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <poll.h>
#include <sstream>
#include <sys/socket.h>
#include <unistd.h>

std::string neighbor_state_name(unsigned short state) {
	if(state & NUD_FAILED) return "FAILED";
	if(state & NUD_INCOMPLETE) return "INCOMPLETE";
	if(state & NUD_REACHABLE) return "REACHABLE";
	if(state & NUD_PROBE) return "PROBE";
	if(state & NUD_DELAY) return "DELAY";
	if(state & NUD_STALE) return "STALE";
	if(state & NUD_PERMANENT) return "PERMANENT";
	if(state & NUD_NOARP) return "NOARP";
	return "NONE";
}

namespace {
std::atomic<uint32_t> sequence{1};

bool append_mac(const rtattr* attr, std::string& out) {
	int length=RTA_PAYLOAD(attr);
	if(length<=0) return false;
	const auto* bytes=static_cast<const unsigned char*>(RTA_DATA(attr));
	std::ostringstream value;
	value << std::hex << std::setfill('0');
	for(int i=0;i<length;++i) {
		if(i) value << ':';
		value << std::setw(2) << static_cast<unsigned>(bytes[i]);
	}
	out=value.str();
	return true;
}

bool read_neighbor(const nlmsghdr* header, unsigned ifindex, in_addr target, NeighborResult& result) {
	if(header->nlmsg_len<NLMSG_LENGTH(sizeof(ndmsg))) return false;
	const auto* neighbor=reinterpret_cast<const ndmsg*>(NLMSG_DATA(header));
	if(neighbor->ndm_family!=AF_INET || neighbor->ndm_ifindex!=static_cast<int>(ifindex) ||
		(neighbor->ndm_flags & NTF_PROXY)) return false;
	int attrs_length=static_cast<int>(header->nlmsg_len)-static_cast<int>(NLMSG_LENGTH(sizeof(ndmsg)));
	auto* attr=reinterpret_cast<const rtattr*>(reinterpret_cast<const unsigned char*>(neighbor)+NLMSG_ALIGN(sizeof(ndmsg)));
	in_addr candidate{};
	bool has_destination=false;
	std::string mac;
	for(;RTA_OK(attr,attrs_length);attr=RTA_NEXT(attr,attrs_length)) {
		if(attr->rta_type==NDA_DST && RTA_PAYLOAD(attr)>=sizeof(candidate)) {
			std::memcpy(&candidate,RTA_DATA(attr),sizeof(candidate));
			has_destination=true;
		} else if(attr->rta_type==NDA_LLADDR) append_mac(attr,mac);
	}
	if(!has_destination || candidate.s_addr!=target.s_addr) return false;
	result.found=header->nlmsg_type!=RTM_DELNEIGH;
	result.state=result.found?neighbor->ndm_state:0;
	result.state_name=result.found?neighbor_state_name(result.state):"missing";
	if(result.found) result.mac=std::move(mac);
	return true;
}
}

bool GatewayNeighborTarget::valid() const {
	in_addr ipv4{};
	return !device.empty() && device.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-")==std::string::npos
		&& inet_pton(AF_INET,address.c_str(),&ipv4)==1 && ipv4.s_addr!=INADDR_ANY;
}

NeighborUpdates::NeighborUpdates() {
	fd=socket(AF_NETLINK,SOCK_RAW|SOCK_CLOEXEC|SOCK_NONBLOCK,NETLINK_ROUTE);
	if(fd<0) return;
	sockaddr_nl local{};
	local.nl_family=AF_NETLINK;
	local.nl_groups=RTMGRP_NEIGH;
	if(bind(fd,reinterpret_cast<sockaddr*>(&local),sizeof(local))<0) {
		close(fd);
		fd=-1;
	}
}

NeighborUpdates::~NeighborUpdates() {
	if(fd>=0) close(fd);
}

std::vector<NeighborResult> NeighborUpdates::read(const GatewayNeighborTarget& target) {
	std::vector<NeighborResult> updates;
	if(fd<0) return updates;
	in_addr address{};
	const unsigned ifindex=target.device.empty()?0:if_nametoindex(target.device.c_str());
	const bool matching=ifindex && inet_pton(AF_INET,target.address.c_str(),&address)==1;
	alignas(nlmsghdr) std::array<unsigned char,16384> buffer{};
	for(int i=0;i<64;++i) {
		sockaddr_nl sender{};
		socklen_t sender_size=sizeof(sender);
		const auto length=recvfrom(fd,buffer.data(),buffer.size(),MSG_TRUNC,
			reinterpret_cast<sockaddr*>(&sender),&sender_size);
		if(length<0) {
			if(errno==EINTR || errno==ENOBUFS) continue;
			break;
		}
		if(!matching || !length || sender.nl_pid!=0 || static_cast<size_t>(length)>buffer.size()) continue;
		int remaining=static_cast<int>(length);
		for(auto* header=reinterpret_cast<nlmsghdr*>(buffer.data());NLMSG_OK(header,remaining);header=NLMSG_NEXT(header,remaining)) {
			if(header->nlmsg_type!=RTM_NEWNEIGH && header->nlmsg_type!=RTM_DELNEIGH) continue;
			NeighborResult result;
			if(read_neighbor(header,ifindex,address,result)) {
				result.available=true;
				updates.push_back(std::move(result));
			}
		}
	}
	return updates;
}

NeighborResult query_ipv4_neighbor(const std::string& address,const std::string& device,int timeout_ms) {
	NeighborResult result;
	if(timeout_ms<=0 || device.empty() || device.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-")!=std::string::npos) {
		result.error_code=EINVAL; return result;
	}
	in_addr target{};
	if(inet_pton(AF_INET,address.c_str(),&target)!=1) { result.error_code=EINVAL; return result; }
	unsigned ifindex=if_nametoindex(device.c_str());
	if(!ifindex) { result.error_code=errno?errno:ENODEV; return result; }
	int fd=socket(AF_NETLINK,SOCK_RAW|SOCK_CLOEXEC,NETLINK_ROUTE);
	if(fd<0) { result.error_code=errno; return result; }
	sockaddr_nl local{}; local.nl_family=AF_NETLINK;
	if(bind(fd,reinterpret_cast<sockaddr*>(&local),sizeof(local))<0) { result.error_code=errno; close(fd); return result; }
	struct {
		nlmsghdr header;
		ndmsg message;
	} request{};
	uint32_t seq=sequence.fetch_add(1);
	request.header.nlmsg_len=NLMSG_LENGTH(sizeof(ndmsg));
	request.header.nlmsg_type=RTM_GETNEIGH;
	request.header.nlmsg_flags=NLM_F_REQUEST|NLM_F_DUMP;
	request.header.nlmsg_seq=seq;
	request.message.ndm_family=AF_INET;
	request.message.ndm_ifindex=static_cast<int>(ifindex);
	sockaddr_nl kernel{}; kernel.nl_family=AF_NETLINK;
	if(sendto(fd,&request,request.header.nlmsg_len,0,reinterpret_cast<sockaddr*>(&kernel),sizeof(kernel))<0) {
		result.error_code=errno; close(fd); return result;
	}
	auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(timeout_ms);
	alignas(nlmsghdr) std::array<unsigned char,16384> buffer{};
	bool done=false;
	while(!done) {
		auto remaining=std::chrono::duration_cast<std::chrono::milliseconds>(deadline-std::chrono::steady_clock::now()).count();
		if(remaining<=0) { result.error_code=ETIMEDOUT; break; }
		pollfd pfd{fd,POLLIN,0};
		int ready=poll(&pfd,1,static_cast<int>(remaining));
		if(ready<0) { if(errno==EINTR) continue; result.error_code=errno; break; }
		if(ready==0) { result.error_code=ETIMEDOUT; break; }
		sockaddr_nl sender{}; iovec iov{buffer.data(),buffer.size()};
		msghdr response{}; response.msg_name=&sender; response.msg_namelen=sizeof(sender); response.msg_iov=&iov; response.msg_iovlen=1;
		ssize_t length=recvmsg(fd,&response,0);
		if(length<0) { if(errno==EINTR) continue; result.error_code=errno; break; }
		if(sender.nl_pid!=0) { result.error_code=EPROTO; break; }
		if(response.msg_flags&MSG_TRUNC) { result.error_code=EMSGSIZE; break; }
		int remaining_bytes=static_cast<int>(length);
		for(nlmsghdr* header=reinterpret_cast<nlmsghdr*>(buffer.data()); NLMSG_OK(header,remaining_bytes); header=NLMSG_NEXT(header,remaining_bytes)) {
			if(header->nlmsg_seq!=seq) continue;
			if(header->nlmsg_type==NLMSG_DONE) {
				if(header->nlmsg_flags&NLM_F_DUMP_INTR) result.error_code=EINTR;
				done=true; break;
			}
			if(header->nlmsg_type==NLMSG_ERROR) {
				if(header->nlmsg_len<NLMSG_LENGTH(sizeof(nlmsgerr))) { result.error_code=EPROTO; done=true; break; }
				const auto* error=reinterpret_cast<const nlmsgerr*>(NLMSG_DATA(header));
				if(error->error) result.error_code=-error->error;
				done=true; break;
			}
			if(header->nlmsg_type==RTM_NEWNEIGH) read_neighbor(header,ifindex,target,result);
		}
	}
	close(fd);
	if(done && !result.error_code) result.available=true;
	if(result.available && !result.found) result.state_name="missing";
	if(result.found && !result.available && !result.error_code) result.error_code=EPROTO;
	return result;
}
