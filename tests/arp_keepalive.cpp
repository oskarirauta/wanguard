#include "arp_keepalive.hpp"

#include <arpa/inet.h>
#include <array>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <net/if.h>
#include <net/if_arp.h>
#include <netinet/ether.h>
#include <netpacket/packet.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace {
constexpr std::size_t eth_arp_len = 42;

void reply_once(const char* device, int delay_ms = 0) {
	unsigned int index = if_nametoindex(device);
	assert(index);
	int fd = socket(AF_PACKET, SOCK_RAW | SOCK_CLOEXEC, htons(ETH_P_ARP));
	assert(fd >= 0);
	sockaddr_ll local{}; local.sll_family=AF_PACKET; local.sll_protocol=htons(ETH_P_ARP); local.sll_ifindex=index;
	assert(bind(fd,reinterpret_cast<sockaddr*>(&local),sizeof(local))==0);
	std::array<unsigned char,2048> request{};
	ssize_t n=recv(fd,request.data(),request.size(),0);
	assert(n>=static_cast<ssize_t>(eth_arp_len));
	assert(request[12]==0x08 && request[13]==0x06 && request[21]==1);
	std::array<unsigned char,eth_arp_len> response{};
	unsigned char peer_mac[6]{};
	int control=socket(AF_INET,SOCK_DGRAM,0); assert(control>=0);
	ifreq req{}; std::snprintf(req.ifr_name,sizeof(req.ifr_name),"%s",device);
	assert(ioctl(control,SIOCGIFHWADDR,&req)==0);
	std::memcpy(peer_mac,req.ifr_hwaddr.sa_data,6); ::close(control);
	std::memcpy(response.data(),request.data()+6,6);
	std::memcpy(response.data()+6,peer_mac,6);
	response[12]=0x08; response[13]=0x06;
	auto* arp=response.data()+14;
	arp[0]=0; arp[1]=1; arp[2]=8; arp[3]=0; arp[4]=6; arp[5]=4; arp[6]=0; arp[7]=2;
	std::memcpy(arp+8,peer_mac,6);
	std::memcpy(arp+14,request.data()+38,4); // requested gateway IPv4
	std::memcpy(arp+18,request.data()+22,6); // request sender hardware
	std::memcpy(arp+24,request.data()+28,4); // request sender IPv4
	if (delay_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
	sockaddr_ll destination{}; destination.sll_family=AF_PACKET; destination.sll_ifindex=index;
	destination.sll_halen=6; std::memcpy(destination.sll_addr,response.data(),6);
	assert(sendto(fd,response.data(),response.size(),0,reinterpret_cast<sockaddr*>(&destination),sizeof(destination))==static_cast<ssize_t>(response.size()));
	::close(fd);
}

long long number(const JSON& j,const char* key) { return j[key].to_number(); }
}

int main(int argc,char** argv) {
	assert(argc==3);
	assert(!confirmed_outage_triggers_arp_keepalive(false,true));
	assert(!confirmed_outage_triggers_arp_keepalive(true,false));
	assert(confirmed_outage_triggers_arp_keepalive(true,true)); // Does not depend on lifecycle alarm thresholds.
	const std::string device=argv[1], peer_mac=argv[2];
	ArpKeepalive keepalive;
	ArpKeepaliveConfig config;
	config.mode="always"; config.interval_seconds=1; config.log_level="full";
	const char* log_path=std::getenv("WANGUARD_ARP_LOG_PATH");
	assert(log_path);
	config.log_path=log_path;
	config.log_max_bytes=8192;
	const auto now=ArpKeepalive::Clock::now();
	const auto wall=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	const char* peer=std::getenv("WANGUARD_ARP_PEER");
	assert(peer);
	std::thread responder(reply_once,peer,8);
	keepalive.configure(config,device,"10.250.137.1","10.250.137.2",peer_mac,true,false,"test",JSON(),now,wall);
	auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
	while(std::chrono::steady_clock::now()<deadline && number(keepalive.status(ArpKeepalive::Clock::now()),"responses_received")==0) {
		keepalive.tick(ArpKeepalive::Clock::now(),wall);
		// Deliberately poll much slower than the reply delay. Kernel receive
		// timestamps must prevent this user-space poll latency being reported as RTT.
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	assert(number(keepalive.status(ArpKeepalive::Clock::now()),"requests_sent")>=1);
	assert(number(keepalive.status(ArpKeepalive::Clock::now()),"responses_received")==1);
	const auto measured_rtt=number(keepalive.status(ArpKeepalive::Clock::now()),"last_rtt_ms");
	assert(measured_rtt>=5 && measured_rtt<40);
	responder.join();
	std::this_thread::sleep_for(std::chrono::milliseconds(30));
	JSON records=keepalive.log()["records"];
	assert(records.type()==JSON::ARRAY && records.size()>=1);
	bool found_unicast=false;
	for(size_t i=0;i<records.size();++i)
		if(records[i]["event"].to_string()=="arp_query" && records[i]["query_type"].to_string()=="unicast" &&
			records[i].contains("sequence") && records[i].contains("sent_at_ms") && records[i].contains("response_at_ms") &&
			records[i].contains("rtt_ms") && records[i].contains("reply_mac")) found_unicast=true;
	assert(found_unicast);
	assert(number(keepalive.status(ArpKeepalive::Clock::now()),"rtt_sample_count") == 1);
	assert(number(keepalive.status(ArpKeepalive::Clock::now()),"minimum_rtt_ms") == measured_rtt);
	assert(number(keepalive.status(ArpKeepalive::Clock::now()),"p95_rtt_ms") == measured_rtt);

	// Switching gateways discards the old socket binding and starts a new target.
	keepalive.configure(config,device,"10.250.137.1","10.250.137.3","",true,false,"test",JSON(),ArpKeepalive::Clock::now(),wall+1);
	deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
	while(std::chrono::steady_clock::now()<deadline && number(keepalive.status(ArpKeepalive::Clock::now()),"timeouts")==0) {
		keepalive.tick(ArpKeepalive::Clock::now(),wall+1);
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	assert(number(keepalive.status(ArpKeepalive::Clock::now()),"timeouts")>=1);

	keepalive.configure(config,device,"","", "",false,false,"link_lost",JSON(),ArpKeepalive::Clock::now(),wall+2);
	JSON status=keepalive.status(ArpKeepalive::Clock::now());
	assert(!status["active"].to_bool());
	assert(status["state"].to_string()=="not_applicable");

	config.mode="automatic";
	config.automatic_hold_seconds=60;
	keepalive.configure(config,device,"10.250.137.1","10.250.137.2",peer_mac,true,true,"confirmed_gateway_unreachable",JSON(),ArpKeepalive::Clock::now(),wall+3);
	assert(keepalive.status(ArpKeepalive::Clock::now())["active"].to_bool());
	std::thread automatic_responder(reply_once,peer,0);
	deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
	while(std::chrono::steady_clock::now()<deadline && number(keepalive.status(ArpKeepalive::Clock::now()),"responses_received")<2) {
		keepalive.tick(ArpKeepalive::Clock::now(),wall+4);
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	assert(number(keepalive.status(ArpKeepalive::Clock::now()),"requests_sent")>=2);
	assert(number(keepalive.status(ArpKeepalive::Clock::now()),"responses_received")>=2);
	automatic_responder.join();
	keepalive.configure(config,device,"10.250.137.1","10.250.137.2",peer_mac,true,false,"maintenance_expired",JSON(),ArpKeepalive::Clock::now()+std::chrono::seconds(61),wall+61003);
	JSON expired=keepalive.status(ArpKeepalive::Clock::now()+std::chrono::seconds(61));
	assert(!expired["active"].to_bool());
	assert(expired["activity_periods"].size() >= 1);
	assert(expired["activity_periods"][0].contains("timeouts") && expired["activity_periods"][0].contains("new_outages"));

	config.mode="disabled";
	keepalive.configure(config,device,"10.250.137.1","10.250.137.2",peer_mac,true,false,"disabled",JSON(),ArpKeepalive::Clock::now(),wall+4);
	assert(keepalive.status(ArpKeepalive::Clock::now())["state"].to_string()=="disabled");
	// Off suppresses routine successful query records but keeps lifecycle evidence.
	config.mode="always"; config.log_level="off";
	config.log_path=std::string(log_path)+".off";
	ArpKeepalive off_keepalive;
	off_keepalive.configure(config,device,"10.250.137.1","10.250.137.2",peer_mac,true,false,"always",JSON(),ArpKeepalive::Clock::now(),wall+5);
	auto off_log=off_keepalive.log()["records"];
	bool saw_activation=false, saw_query=false;
	for(size_t i=0;i<off_log.size();++i) {
		saw_activation |= off_log[i]["event"].to_string()=="activated";
		saw_query |= off_log[i]["event"].to_string()=="arp_query";
	}
	assert(saw_activation && !saw_query);
	return 0;
}
