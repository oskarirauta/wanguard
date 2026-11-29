#include "probes.hpp"

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <algorithm>
#include <poll.h>
#include <algorithm>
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

bool encode_name(const std::string& name,std::vector<uint8_t>& out) {
	if(name.empty() || name.front()=='.' || name.front()=='-' || name.size()>253) return false;
	size_t start=0;
	while(start<name.size()) {
		size_t end=name.find('.',start);
		if(end==std::string::npos) end=name.size();
		size_t n=end-start;
		if(n==0 || n>63 || name[start]=='-' || name[end-1]=='-') return false;
		for(size_t i=start;i<end;++i)
			if(!((name[i]>='a'&&name[i]<='z')||(name[i]>='A'&&name[i]<='Z')||(name[i]>='0'&&name[i]<='9')||name[i]=='-')) return false;
		out.push_back((uint8_t)n);
		out.insert(out.end(),name.begin()+start,name.begin()+end);
		start=end+1;
	}
	out.push_back(0);
	return true;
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
	result.available=true;
	uint16_t seq=sequence.fetch_add(1);
	uint16_t id=(uint16_t)(getpid()&0xffff);
	if(ping_socket) { sockaddr_in local{}; socklen_t len=sizeof(local); if(getsockname(fd,(sockaddr*)&local,&len)==0 && local.sin_port) id=ntohs(local.sin_port); }
	std::array<uint8_t,32> packet{};
	auto* h=reinterpret_cast<icmphdr*>(packet.data());
	h->type=ICMP_ECHO; h->code=0; h->un.echo.id=htons(id); h->un.echo.sequence=htons(seq);	
	std::memcpy(packet.data()+sizeof(icmphdr),&start,std::min(sizeof(start),packet.size()-sizeof(icmphdr)));
	h->checksum=checksum(packet.data(),packet.size());
	if(sendto(fd,packet.data(),packet.size(),0,(sockaddr*)&dest,sizeof(dest))!=(ssize_t)packet.size()) { result.error_code=errno; close(fd); return finish(result,start); }
	auto deadline=start+std::chrono::seconds(std::clamp(timeout_seconds,1,30));
	std::array<uint8_t,2048> reply{};
	for(;;) {
		auto left=std::chrono::duration_cast<std::chrono::milliseconds>(deadline-Clock::now()).count();
		if(left<=0) { result.timed_out=true; break; }
		int ready=wait_readable(fd,(int)left);
		if(ready==0) { result.timed_out=true; break; }
		if(ready<0) { result.error_code=errno; break; }
		sockaddr_in from{}; socklen_t from_len=sizeof(from);
		ssize_t n=recvfrom(fd,reply.data(),reply.size(),0,(sockaddr*)&from,&from_len);
		if(n<0) { if(errno==EINTR) continue; result.error_code=errno; break; }
		if(from.sin_addr.s_addr!=dest.sin_addr.s_addr) continue;
		size_t offset=0;
		if(!ping_socket && n>0 && (reply[0]>>4)==4) offset=(reply[0]&0x0f)*4;
		if((size_t)n<offset+sizeof(icmphdr)) continue;
		auto* rh=reinterpret_cast<const icmphdr*>(reply.data()+offset);
		if(rh->type==ICMP_ECHOREPLY && rh->un.echo.id==htons(id) && rh->un.echo.sequence==htons(seq)) { result.success=true; break; }
	}
	close(fd); return finish(result,start);
}

ProbeResult dns_probe(const std::string& name,const std::string& server,const std::string& device,int timeout_seconds) {
	auto start=Clock::now(); ProbeResult result;
	if(server!="127.0.0.1" && device.empty()) { result.error_code=ENODEV; return finish(result,start); }
	sockaddr_in dest{}; dest.sin_family=AF_INET; dest.sin_port=htons(53);
	if(inet_pton(AF_INET,server.c_str(),&dest.sin_addr)!=1) { result.error_code=EINVAL; return finish(result,start); }
	std::vector<uint8_t> query(12,0);
	uint16_t id=sequence.fetch_add(1); query[0]=(uint8_t)(id>>8); query[1]=(uint8_t)id; query[2]=1; query[5]=1;
	if(!encode_name(name,query)) { result.error_code=EINVAL; return finish(result,start); }
	query.insert(query.end(),{0,1,0,1});
	int fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,IPPROTO_UDP);
	if(fd<0) { result.error_code=errno; return finish(result,start); }
	if(!bind_device(fd,device)) { result.error_code=errno; close(fd); return finish(result,start); }
	result.available=true;
	if(sendto(fd,query.data(),query.size(),0,(sockaddr*)&dest,sizeof(dest))!=(ssize_t)query.size()) { result.error_code=errno; close(fd); return finish(result,start); }
	int ready=wait_readable(fd,std::clamp(timeout_seconds,1,30)*1000);
	if(ready==0) { result.timed_out=true; close(fd); return finish(result,start); }
	if(ready<0) { result.error_code=errno; close(fd); return finish(result,start); }
	std::array<uint8_t,4096> response{}; sockaddr_in from{}; socklen_t from_len=sizeof(from);
	ssize_t n=recvfrom(fd,response.data(),response.size(),0,(sockaddr*)&from,&from_len);
	if(n<0) { result.error_code=errno; close(fd); return finish(result,start); }
	close(fd);
	if(n<12 || from.sin_addr.s_addr!=dest.sin_addr.s_addr || from.sin_port!=dest.sin_port || response[0]!=(uint8_t)(id>>8) || response[1]!=(uint8_t)id || !(response[2]&0x80)) { result.error_code=EPROTO; return finish(result,start); }
	result.response_code=response[3]&0x0f; result.answer_count=(response[6]<<8)|response[7];
	result.success=result.response_code==0 && result.answer_count>0;
	return finish(result,start);
}
