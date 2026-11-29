#include "probes.hpp"
#include "dns_wire.hpp"

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <algorithm>
#include <poll.h>
#include <vector>
#include <sys/socket.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/ip.h>
#include <netinet/ip_icmp.h>

namespace {
using Clock = std::chrono::steady_clock;
std::atomic<uint16_t> sequence{1};

uint16_t checksum(const uint8_t* data, size_t len) {
	uint32_t sum=0;
	while(len>1) { sum += (uint16_t(data[0])<<8)|data[1]; data+=2; len-=2; }
	if(len) sum += uint16_t(data[0])<<8;
	while(sum>>16) sum=(sum&0xffff)+(sum>>16);
	return htons((uint16_t)~sum);
}

bool bind_device(int fd,const std::string& device) {
	if(device.empty()) return true;
	return setsockopt(fd,SOL_SOCKET,SO_BINDTODEVICE,device.c_str(),device.size()+1)==0;
}

int wait_readable(int fd,int timeout_ms) {
	pollfd pfd{fd,POLLIN,0};
	int rc;
	do { rc=poll(&pfd,1,timeout_ms); } while(rc<0 && errno==EINTR);
	return rc;
}

void socket_failure(ProbeResult& result, int error) {
	result.error_code=error;
	switch(error) {
		case ENETUNREACH:
		case EHOSTUNREACH:
		case ECONNREFUSED:
		case ETIMEDOUT:
			result.available=true;
			break;
		default:
			result.available=false;
	}
}

ProbeResult finish(ProbeResult r,Clock::time_point start) {
	r.duration_ms=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start).count();
	return r;
}
}

ProbeResult icmp_probe(const std::string& host,const std::string& device,int timeout_seconds) {
	auto start=Clock::now(); ProbeResult result;
	if(device.empty()) { result.error_code=ENODEV; return finish(result,start); }
	sockaddr_in dest{}; dest.sin_family=AF_INET;
	if(inet_pton(AF_INET,host.c_str(),&dest.sin_addr)!=1) { result.error_code=EINVAL; return finish(result,start); }
	int fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,IPPROTO_ICMP);
	bool ping_socket=fd>=0;
	if(fd<0) fd=socket(AF_INET,SOCK_RAW|SOCK_CLOEXEC,IPPROTO_ICMP);
	if(fd<0) { result.error_code=errno; return finish(result,start); }
	if(!bind_device(fd,device)) { result.error_code=errno; close(fd); return finish(result,start); }
	uint16_t seq=sequence.fetch_add(1);
	uint16_t id=(uint16_t)(getpid()&0xffff);
	alignas(icmphdr) std::array<uint8_t,32> packet{};
	auto* h=reinterpret_cast<icmphdr*>(packet.data());
	h->type=ICMP_ECHO; h->code=0; h->un.echo.id=htons(id); h->un.echo.sequence=htons(seq);	
	std::memcpy(packet.data()+sizeof(icmphdr),&start,std::min(sizeof(start),packet.size()-sizeof(icmphdr)));
	h->checksum=checksum(packet.data(),packet.size());
	const auto sent=sendto(fd,packet.data(),packet.size(),0,(sockaddr*)&dest,sizeof(dest));
	if(sent!=static_cast<ssize_t>(packet.size())) {
		socket_failure(result,sent<0?errno:EIO);
		close(fd);
		return finish(result,start);
	}
	if(ping_socket) {
		sockaddr_in local{};
		socklen_t len=sizeof(local);
		const int lookup=getsockname(fd,(sockaddr*)&local,&len);
		if(lookup<0 || !local.sin_port) {
			result.error_code=lookup<0?errno:EIO;
			close(fd);
			return finish(result,start);
		}
		id=ntohs(local.sin_port);
	}
	result.available=true;
	auto deadline=start+std::chrono::seconds(std::clamp(timeout_seconds,1,30));
	std::array<uint8_t,2048> reply{};
	for(;;) {
		auto left=std::chrono::duration_cast<std::chrono::milliseconds>(deadline-Clock::now()).count();
		if(left<=0) { result.timed_out=true; break; }
		int ready=wait_readable(fd,(int)left);
		if(ready==0) { result.timed_out=true; break; }
		if(ready<0) { socket_failure(result,errno); break; }
		sockaddr_in from{}; socklen_t from_len=sizeof(from);
		ssize_t n=recvfrom(fd,reply.data(),reply.size(),MSG_DONTWAIT,(sockaddr*)&from,&from_len);
		if(n<0) { if(errno==EINTR || errno==EAGAIN) continue; socket_failure(result,errno); break; }
		if(from.sin_addr.s_addr!=dest.sin_addr.s_addr) continue;
		size_t offset=0;
		if(!ping_socket && n>0 && (reply[0]>>4)==4) offset=(reply[0]&0x0f)*4;
		if((size_t)n<offset+sizeof(icmphdr)) continue;
		icmphdr header{};
		std::memcpy(&header,reply.data()+offset,sizeof(header));
		if(header.type==ICMP_ECHOREPLY && header.code==0 &&
		   header.un.echo.id==htons(id) && header.un.echo.sequence==htons(seq) &&
		   static_cast<size_t>(n)>=offset+packet.size() &&
		   std::memcmp(reply.data()+offset+sizeof(header),packet.data()+sizeof(header),
		               packet.size()-sizeof(header))==0) {
			result.success=true;
			break;
		}
	}
	close(fd); return finish(result,start);
}

ProbeResult dns_probe(const std::string& name,const std::string& server,const std::string& device,int timeout_seconds) {
	auto start=Clock::now(); ProbeResult result;
	sockaddr_in dest{}; dest.sin_family=AF_INET; dest.sin_port=htons(53);
	if(inet_pton(AF_INET,server.c_str(),&dest.sin_addr)!=1) { result.error_code=EINVAL; return finish(result,start); }
	uint16_t id=sequence.fetch_add(1);
	std::vector<uint8_t> query;
	if(!dns_wire::build_a_query(name,id,query)) { result.error_code=EINVAL; return finish(result,start); }
	int fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,IPPROTO_UDP);
	if(fd<0) { result.error_code=errno; return finish(result,start); }
	if(!bind_device(fd,device)) { result.error_code=errno; close(fd); return finish(result,start); }
	const auto sent=sendto(fd,query.data(),query.size(),0,(sockaddr*)&dest,sizeof(dest));
	if(sent!=static_cast<ssize_t>(query.size())) {
		socket_failure(result,sent<0?errno:EIO);
		close(fd);
		return finish(result,start);
	}
	result.available=true;
	const auto deadline=start+std::chrono::seconds(std::clamp(timeout_seconds,1,30));
	std::array<uint8_t,4096> response{};
	for(;;) {
		const auto left=std::chrono::duration_cast<std::chrono::milliseconds>(deadline-Clock::now()).count();
		const int ready=left>0?wait_readable(fd,static_cast<int>(left)):0;
		if(ready==0) { result.timed_out=true; break; }
		if(ready<0) { socket_failure(result,errno); break; }
		sockaddr_in from{};
		socklen_t from_len=sizeof(from);
		const auto n=recvfrom(fd,response.data(),response.size(),MSG_DONTWAIT,(sockaddr*)&from,&from_len);
		if(n<0) {
			if(errno==EINTR || errno==EAGAIN) continue;
			socket_failure(result,errno);
			break;
		}
		if(from.sin_addr.s_addr!=dest.sin_addr.s_addr || from.sin_port!=dest.sin_port) continue;
		const auto parsed=dns_wire::parse_response(response.data(),static_cast<size_t>(n),query);
		if(!parsed.valid) continue;
		result.response_code=parsed.rcode;
		result.answer_count=parsed.answers;
		result.truncated=parsed.truncated;
		result.success=parsed.success;
		break;
	}
	close(fd);
	return finish(result,start);
}
