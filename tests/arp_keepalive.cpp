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
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unordered_set>
#include <atomic>
#include <unistd.h>

namespace {
constexpr std::size_t eth_arp_len = 42;

void reply_expected(const char* device, const char* expected_mac, bool expect_broadcast, int delay_ms = 0,
		std::chrono::steady_clock::time_point* captured_at = nullptr, std::atomic<bool>* ready = nullptr) {
	unsigned int index = if_nametoindex(device);
	assert(index);
	int fd = socket(AF_PACKET, SOCK_RAW | SOCK_CLOEXEC, htons(ETH_P_ARP));
	assert(fd >= 0);
	sockaddr_ll local{}; local.sll_family=AF_PACKET; local.sll_protocol=htons(ETH_P_ARP); local.sll_ifindex=index;
	assert(bind(fd,reinterpret_cast<sockaddr*>(&local),sizeof(local))==0);
	if (ready) ready->store(true, std::memory_order_release);
	std::array<unsigned char,2048> request{};
	std::array<unsigned char,eth_arp_len> response{};
	unsigned char peer_mac[6]{};
	int control=socket(AF_INET,SOCK_DGRAM,0); assert(control>=0);
	ifreq req{}; std::snprintf(req.ifr_name,sizeof(req.ifr_name),"%s",device);
	assert(ioctl(control,SIOCGIFHWADDR,&req)==0);
	std::memcpy(peer_mac,req.ifr_hwaddr.sa_data,6); ::close(control);
	unsigned char expected[6]{}; unsigned int m[6]{};
	assert(std::sscanf(expected_mac,"%x:%x:%x:%x:%x:%x",&m[0],&m[1],&m[2],&m[3],&m[4],&m[5])==6);
	for(unsigned i=0;i<6;++i) expected[i]=static_cast<unsigned char>(m[i]);
	ssize_t n=recv(fd,request.data(),request.size(),0);
	if (captured_at) *captured_at = std::chrono::steady_clock::now();
	assert(n>=static_cast<ssize_t>(eth_arp_len));
	assert(request[12]==0x08 && request[13]==0x06 && request[21]==1);
	if (expect_broadcast) {
		for (int i=0;i<6;++i) assert(request[i]==0xff);
		for (int i=0;i<6;++i) assert(request[32+i]==0xff);
	} else {
		assert(std::memcmp(request.data(),expected,6)==0);
		assert(std::memcmp(request.data()+32,expected,6)==0);
	}
	std::memcpy(response.data(),request.data()+6,6);
	std::memcpy(response.data()+6,peer_mac,6);
	response[12]=0x08; response[13]=0x06;
	auto* arp=response.data()+14;
	arp[0]=0; arp[1]=1; arp[2]=8; arp[3]=0; arp[4]=6; arp[5]=4; arp[6]=0; arp[7]=2;
	std::memcpy(arp+8,peer_mac,6);
	std::memcpy(arp+14,request.data()+38,4);
	std::memcpy(arp+18,request.data()+22,6);
	std::memcpy(arp+24,request.data()+28,4);
	if (delay_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
	sockaddr_ll destination{}; destination.sll_family=AF_PACKET; destination.sll_ifindex=index;
	destination.sll_halen=6; std::memcpy(destination.sll_addr,response.data(),6);
	assert(sendto(fd,response.data(),response.size(),0,reinterpret_cast<sockaddr*>(&destination),sizeof(destination))==static_cast<ssize_t>(response.size()));
	::close(fd);
}


void reply_cycle(const char* device, const char* expected_mac, int count,
	std::vector<std::chrono::steady_clock::time_point>* captured) {
	unsigned int index=if_nametoindex(device); assert(index);
	int fd=socket(AF_PACKET,SOCK_RAW|SOCK_CLOEXEC,htons(ETH_P_ARP)); assert(fd>=0);
	sockaddr_ll local{};local.sll_family=AF_PACKET;local.sll_protocol=htons(ETH_P_ARP);local.sll_ifindex=index;
	assert(bind(fd,reinterpret_cast<sockaddr*>(&local),sizeof(local))==0);
	unsigned char peer_mac[6]{};int control=socket(AF_INET,SOCK_DGRAM,0);assert(control>=0);
	ifreq req{};std::snprintf(req.ifr_name,sizeof(req.ifr_name),"%s",device);assert(ioctl(control,SIOCGIFHWADDR,&req)==0);
	std::memcpy(peer_mac,req.ifr_hwaddr.sa_data,6);::close(control);
	unsigned int m[6]{};assert(std::sscanf(expected_mac,"%x:%x:%x:%x:%x:%x",&m[0],&m[1],&m[2],&m[3],&m[4],&m[5])==6);
	unsigned char expected[6]{};for(unsigned i=0;i<6;++i)expected[i]=static_cast<unsigned char>(m[i]);
	for(int n=0;n<count;++n){
		std::array<unsigned char,2048> request{};std::array<unsigned char,eth_arp_len> response{};sockaddr_ll source{};socklen_t sl=sizeof(source);
		ssize_t got=0;
		do {
			got=recvfrom(fd,request.data(),request.size(),0,reinterpret_cast<sockaddr*>(&source),&sl);
			assert(got>=static_cast<ssize_t>(eth_arp_len));
		} while (request[12]!=0x08 || request[13]!=0x06 || request[20]!=0 || request[21]!=1);
		captured->push_back(std::chrono::steady_clock::now());assert(request[12]==8&&request[13]==6);
		if(n==0){for(int i=0;i<6;++i)assert(request[i]==0xff&&request[32+i]==0xff);}
		else {assert(std::memcmp(request.data(),expected,6)==0);assert(std::memcmp(request.data()+32,expected,6)==0);}
		std::memcpy(response.data(),request.data()+6,6);std::memcpy(response.data()+6,peer_mac,6);response[12]=8;response[13]=6;
		auto* arp=response.data()+14;arp[0]=0;arp[1]=1;arp[2]=8;arp[3]=0;arp[4]=6;arp[5]=4;arp[6]=0;arp[7]=2;
		std::memcpy(arp+8,peer_mac,6);std::memcpy(arp+14,request.data()+38,4);std::memcpy(arp+18,request.data()+22,6);std::memcpy(arp+24,request.data()+28,4);
		sockaddr_ll dst{};dst.sll_family=AF_PACKET;dst.sll_ifindex=index;dst.sll_halen=6;std::memcpy(dst.sll_addr,response.data(),6);
		assert(sendto(fd,response.data(),response.size(),0,reinterpret_cast<sockaddr*>(&dst),sizeof(dst))==static_cast<ssize_t>(response.size()));
	}
	::close(fd);
}

void capture_requests(const char* device, int count,
	std::vector<std::chrono::steady_clock::time_point>* captured) {
	unsigned int index=if_nametoindex(device); assert(index);
	int fd=socket(AF_PACKET,SOCK_RAW|SOCK_CLOEXEC,htons(ETH_P_ARP)); assert(fd>=0);
	sockaddr_ll local{}; local.sll_family=AF_PACKET; local.sll_protocol=htons(ETH_P_ARP); local.sll_ifindex=index;
	assert(bind(fd,reinterpret_cast<sockaddr*>(&local),sizeof(local))==0);
	for(int i=0;i<count;++i) {
		std::array<unsigned char,2048> packet{}; sockaddr_ll source{}; socklen_t sl=sizeof(source);
		ssize_t n=0;
		do { n=recvfrom(fd,packet.data(),packet.size(),0,reinterpret_cast<sockaddr*>(&source),&sl); assert(n>=static_cast<ssize_t>(eth_arp_len)); }
		while(packet[12]!=0x08||packet[13]!=0x06||packet[20]!=0||packet[21]!=1);
		captured->push_back(std::chrono::steady_clock::now());
	}
	::close(fd);
}

void compare_busybox_reference(const std::string& device, const std::string& peer,
		const std::string& peer_mac) {
	const char* loader = std::getenv("WANGUARD_ARPING_LOADER");
	const char* library_path = std::getenv("WANGUARD_ARPING_LIBRARY_PATH");
	const char* busybox = std::getenv("WANGUARD_ARPING_BUSYBOX");
	if (!loader || !library_path || !busybox) return;
	std::chrono::steady_clock::time_point first{}, second{};
	std::atomic<bool> first_ready{false}, second_ready{false};
	std::thread first_reply(reply_expected, peer.c_str(), peer_mac.c_str(), true, 0, &first, &first_ready);
	while (!first_ready.load(std::memory_order_acquire)) std::this_thread::yield();
	pid_t child = fork();
	assert(child >= 0);
	if (child == 0) {
		char* const args[] = { const_cast<char*>(loader), const_cast<char*>("--library-path"),
			const_cast<char*>(library_path), const_cast<char*>(busybox), const_cast<char*>("arping"),
			const_cast<char*>("-q"), const_cast<char*>("-c"), const_cast<char*>("2"),
			const_cast<char*>("-w"), const_cast<char*>("4"), const_cast<char*>("-I"),
			const_cast<char*>(device.c_str()), const_cast<char*>("-s"),
			const_cast<char*>("10.250.137.1"), const_cast<char*>("10.250.137.2"), nullptr };
		execv(loader, args);
		_exit(127);
	}
	first_reply.join();
	std::thread second_reply(reply_expected, peer.c_str(), peer_mac.c_str(), false, 0, &second, &second_ready);
	while (!second_ready.load(std::memory_order_acquire)) std::this_thread::yield();
	int status = 0;
	assert(waitpid(child, &status, 0) == child);
	second_reply.join();
	assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	const auto interval = std::chrono::duration_cast<std::chrono::milliseconds>(second-first).count();
	assert(interval >= 700 && interval <= 1400);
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
	assert(config.log_max_bytes == 131072);
	config.mode="always"; config.interval_seconds=1; config.log_level="full";
	const char* log_path=std::getenv("WANGUARD_ARP_LOG_PATH");
	assert(log_path);
	config.log_path=log_path;
	config.log_max_bytes=8192;
	const auto now=ArpKeepalive::Clock::now();
	const auto wall=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	const char* peer=std::getenv("WANGUARD_ARP_PEER");
	assert(peer);
	std::thread responder(reply_expected,peer,peer_mac.c_str(),true,8,nullptr,nullptr);
	keepalive.configure(config,device,"10.250.137.1","10.250.137.2",peer_mac,true,false,"test",JSON(),now,wall);
	auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
	while(std::chrono::steady_clock::now()<deadline && number(keepalive.status(ArpKeepalive::Clock::now()),"responses_received")<1) {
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
	std::thread unicast_responder(reply_expected,peer,peer_mac.c_str(),false,8,nullptr,nullptr);
	deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
	while(std::chrono::steady_clock::now()<deadline && number(keepalive.status(ArpKeepalive::Clock::now()),"responses_received")<2) {
		keepalive.tick(ArpKeepalive::Clock::now(),wall);
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
	}
	assert(number(keepalive.status(ArpKeepalive::Clock::now()),"requests_sent")>=2);
	assert(number(keepalive.status(ArpKeepalive::Clock::now()),"responses_received")==2);
	unicast_responder.join();
	std::this_thread::sleep_for(std::chrono::milliseconds(30));
	JSON records=keepalive.log()["records"];
	assert(records.type()==JSON::ARRAY && records.size()>=1);
	std::unordered_set<std::string> distinct_records;
	for(size_t i=0;i<records.size();++i)
		assert(distinct_records.insert(records[i].dump_minified()).second);
	bool found_unicast=false;
	for(size_t i=0;i<records.size();++i)
		if(records[i]["event"].to_string()=="arp_query" && records[i]["query_type"].to_string()=="unicast" &&
			records[i].contains("sequence") && records[i].contains("sent_at_ms") && records[i].contains("response_at_ms") &&
			records[i].contains("rtt_ms") && records[i].contains("reply_mac")) found_unicast=true;
	assert(found_unicast);
	std::vector<std::int64_t> send_times;
	std::string first_type;
	for(size_t i=0;i<records.size();++i) if(records[i]["event"].to_string()=="arp_query") {
		if(send_times.empty()) first_type=records[i]["query_type"].to_string();
		send_times.push_back(records[i]["sent_at_ms"].to_number());
	}
	assert(send_times.size() >= 2 && first_type == "broadcast");
	assert(send_times[1] - send_times[0] >= 900 && send_times[1] - send_times[0] <= 1100);
	assert(number(keepalive.status(ArpKeepalive::Clock::now()),"rtt_sample_count") == 2);
	const auto rtt_status=keepalive.status(ArpKeepalive::Clock::now());
	assert(number(rtt_status,"minimum_rtt_ms") <= measured_rtt);
	assert(number(rtt_status,"maximum_rtt_ms") >= measured_rtt);
	assert(number(rtt_status,"p95_rtt_ms") == number(rtt_status,"maximum_rtt_ms"));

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
	const auto automatic_requests_before=number(keepalive.status(ArpKeepalive::Clock::now()),"requests_sent");
	const auto automatic_replies_before=number(keepalive.status(ArpKeepalive::Clock::now()),"responses_received");
	std::thread automatic_responder(reply_expected,peer,peer_mac.c_str(),true,0,nullptr,nullptr);
	deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
	while(std::chrono::steady_clock::now()<deadline && number(keepalive.status(ArpKeepalive::Clock::now()),"responses_received")<automatic_replies_before+1) {
		keepalive.tick(ArpKeepalive::Clock::now(),wall+4);
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	assert(number(keepalive.status(ArpKeepalive::Clock::now()),"requests_sent")>=automatic_requests_before+1);
	assert(number(keepalive.status(ArpKeepalive::Clock::now()),"responses_received")>=automatic_replies_before+1);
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
	std::string reset_error;
	assert(off_keepalive.reset_history(reset_error));
	auto reset_status=off_keepalive.status(ArpKeepalive::Clock::now());
	assert(reset_status["active"].to_bool());
	assert(number(reset_status,"requests_sent")==0 && number(reset_status,"responses_received")==0);
	assert(reset_status["activity_periods"].size()==0);
	assert(reset_status["current_activity_period"]["activation_reason"].to_string()=="history_reset_while_active");
	assert(off_keepalive.log()["records"].size()==0);
	// Invalid numeric values are bounded by the production configuration
	// boundary, so they cannot create a zero-request or unbounded cycle.
	ArpKeepalive bounded;
	ArpKeepaliveConfig bounded_config=config;
	bounded_config.mode="always"; bounded_config.requests_per_cycle=0;
	bounded_config.log_path=std::string(log_path)+".bounded";
	bounded.configure(bounded_config,device,"10.250.137.1","10.250.137.2",peer_mac,true,false,"test",JSON(),ArpKeepalive::Clock::now(),wall+6);
	assert(number(bounded.status(ArpKeepalive::Clock::now()),"requests_per_cycle")==1);
	bounded_config.requests_per_cycle=6;
	bounded.configure(bounded_config,device,"10.250.137.1","10.250.137.2",peer_mac,true,false,"test",JSON(),ArpKeepalive::Clock::now(),wall+7);
	assert(number(bounded.status(ArpKeepalive::Clock::now()),"requests_per_cycle")==5);

	// A multi-request cycle is asynchronous, one request is outstanding at a
	// time, and only its first request uses broadcast discovery.
	ArpKeepalive multi;
	ArpKeepaliveConfig multi_config=config; multi_config.mode="always"; multi_config.log_level="full";
	multi_config.requests_per_cycle=3; multi_config.log_path=std::string(log_path)+".multi";
	std::vector<std::chrono::steady_clock::time_point> cycle_sends;
	std::thread cycle_responder(reply_cycle,peer,peer_mac.c_str(),3,&cycle_sends);
	multi.configure(multi_config,device,"10.250.137.1","10.250.137.2",peer_mac,true,false,"test",JSON(),ArpKeepalive::Clock::now(),wall+6);
	deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
	while(std::chrono::steady_clock::now()<deadline && number(multi.status(ArpKeepalive::Clock::now()),"responses_received")<3) {
		multi.tick(ArpKeepalive::Clock::now(),wall+6); std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	cycle_responder.join();
	assert(cycle_sends.size()==3);
	const auto cycle_gap1=std::chrono::duration_cast<std::chrono::milliseconds>(cycle_sends[1]-cycle_sends[0]).count();
	const auto cycle_gap2=std::chrono::duration_cast<std::chrono::milliseconds>(cycle_sends[2]-cycle_sends[1]).count();
	if(cycle_gap1<90||cycle_gap2<90) std::fprintf(stderr,"cycle gaps %lld / %lld ms\n",(long long)cycle_gap1,(long long)cycle_gap2);
	assert(cycle_gap1>=90); assert(cycle_gap2>=90);
	const auto multi_status=multi.status(ArpKeepalive::Clock::now());
	assert(number(multi_status,"requests_sent")==3 && number(multi_status,"responses_received")==3);
	assert(number(multi_status,"cycles_completed")==1 && number(multi_status,"cycles_successful")==1);
	JSON multi_records=multi.log()["records"]; int cycle_queries=0;
	for(size_t i=0;i<multi_records.size();++i) if(multi_records[i]["event"].to_string()=="arp_query") {
		assert(multi_records[i].contains("cycle_id") && multi_records[i].contains("cycle_index"));
		assert(multi_records[i]["requests_expected"].to_number()==3); ++cycle_queries;
	}
	assert(cycle_queries==3);

	// Bounded disk history rotates the active file into one backup while the
	// combined size remains within the configured maximum.
	const std::string rotation_path=std::string(log_path)+".rotation";
	std::vector<std::chrono::steady_clock::time_point> rotation_sends;
	std::thread rotation_responder(reply_cycle,peer,peer_mac.c_str(),50,&rotation_sends);
	{
		ArpKeepalive rotating;
		ArpKeepaliveConfig rotation_config=config;
		rotation_config.mode="always"; rotation_config.log_level="full";
		rotation_config.requests_per_cycle=5; rotation_config.log_max_bytes=8192;
		rotation_config.log_path=rotation_path;
		rotating.configure(rotation_config,device,"10.250.137.1","10.250.137.2",peer_mac,true,false,
			"rotation test",JSON(),ArpKeepalive::Clock::now(),wall+8);
		deadline=std::chrono::steady_clock::now()+std::chrono::seconds(25);
		while(std::chrono::steady_clock::now()<deadline && number(rotating.status(ArpKeepalive::Clock::now()),"responses_received")<50) {
			rotating.tick(ArpKeepalive::Clock::now(),wall+8);
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		assert(number(rotating.status(ArpKeepalive::Clock::now()),"responses_received")==50);
		rotation_responder.join();
	}
	struct stat active_log{}, rotated_log{};
	assert(stat(rotation_path.c_str(),&active_log)==0 && stat((rotation_path+".1").c_str(),&rotated_log)==0);
	assert(active_log.st_size>0 && rotated_log.st_size>0);
	assert(active_log.st_size<=4096 && rotated_log.st_size<=4096);
	assert(active_log.st_size+rotated_log.st_size<=8192);

	// A late answer arriving after the production 750 ms timeout must not be
	// counted as a reply to a later request or as a successful response.
	ArpKeepalive late_reply;
	ArpKeepaliveConfig late_config=config; late_config.mode="always"; late_config.interval_seconds=10;
	late_config.log_level="full"; late_config.requests_per_cycle=1;
	late_config.log_path=std::string(log_path)+".late-reply";
	const auto late_reply_before=number(late_reply.status(ArpKeepalive::Clock::now()),"responses_received");
	std::thread delayed_responder(reply_expected,peer,peer_mac.c_str(),true,900,nullptr,nullptr);
	late_reply.configure(late_config,device,"10.250.137.1","10.250.137.2",peer_mac,true,false,"late test",JSON(),ArpKeepalive::Clock::now(),wall+40);
	deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(1300);
	while(std::chrono::steady_clock::now()<deadline && number(late_reply.status(ArpKeepalive::Clock::now()),"timeouts")<1) {
		late_reply.tick(ArpKeepalive::Clock::now(),wall+40); std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	while(std::chrono::steady_clock::now()<deadline) { late_reply.tick(ArpKeepalive::Clock::now(),wall+41); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
	delayed_responder.join();
	const auto late_status=late_reply.status(ArpKeepalive::Clock::now());
	assert(number(late_status,"requests_sent")==1);
	assert(number(late_status,"timeouts")==1);
	assert(number(late_status,"responses_received")==late_reply_before);

	// Every request in a multi-request cycle can time out. They remain
	// sequential, the cycle fails once, and no missing reply becomes an RTT.
	ArpKeepalive failed_cycle;
	ArpKeepaliveConfig failed_config=multi_config; failed_config.requests_per_cycle=3;
	failed_config.interval_seconds=10; failed_config.log_path=std::string(log_path)+".all-timeout";
	std::vector<std::chrono::steady_clock::time_point> timeout_sends;
	std::thread timeout_capture(capture_requests,peer,3,&timeout_sends);
	failed_cycle.configure(failed_config,device,"10.250.137.1","10.250.137.2",peer_mac,true,false,"timeout test",JSON(),ArpKeepalive::Clock::now(),wall+41);
	deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
	while(std::chrono::steady_clock::now()<deadline && number(failed_cycle.status(ArpKeepalive::Clock::now()),"cycles_completed")<1) {
		failed_cycle.tick(ArpKeepalive::Clock::now(),wall+42); std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	timeout_capture.join();
	const auto failed_status=failed_cycle.status(ArpKeepalive::Clock::now());
	assert(timeout_sends.size()==3);
	assert(number(failed_status,"requests_sent")==3 && number(failed_status,"responses_received")==0);
	assert(number(failed_status,"timeouts")==3 && number(failed_status,"errors")==0);
	assert(number(failed_status,"cycles_completed")==1 && number(failed_status,"cycles_failed")==1);
	assert(number(failed_status,"rtt_sample_count")==0);
	for(std::size_t i=1;i<timeout_sends.size();++i)
		assert(std::chrono::duration_cast<std::chrono::milliseconds>(timeout_sends[i]-timeout_sends[i-1]).count()>=700);

	// Exercise every supported request count against the real production
	// packet path. The veth responder verifies one request at a time, the
	// broadcast discovery packet, then learned-MAC unicast packets.
	for (int request_count : {2, 4, 5}) {
		ArpKeepalive cycle;
		ArpKeepaliveConfig cycle_config=multi_config;
		cycle_config.requests_per_cycle=request_count;
		cycle_config.log_path=std::string(log_path)+".cycle-"+std::to_string(request_count);
		std::vector<std::chrono::steady_clock::time_point> sent_at;
		std::thread responder(reply_cycle,peer,peer_mac.c_str(),request_count,&sent_at);
		cycle.configure(cycle_config,device,"10.250.137.1","10.250.137.2",peer_mac,true,false,"test",JSON(),ArpKeepalive::Clock::now(),wall+20+request_count);
		deadline=std::chrono::steady_clock::now()+std::chrono::seconds(4);
		while(std::chrono::steady_clock::now()<deadline && number(cycle.status(ArpKeepalive::Clock::now()),"responses_received")<request_count) {
			cycle.tick(ArpKeepalive::Clock::now(),wall+20+request_count);
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
		responder.join();
		const auto result=cycle.status(ArpKeepalive::Clock::now());
		assert(sent_at.size()==static_cast<std::size_t>(request_count));
		assert(number(result,"requests_sent")==request_count);
		assert(number(result,"responses_received")==request_count);
		assert(number(result,"cycles_completed")==1 && number(result,"cycles_successful")==1);
		for (std::size_t i=1;i<sent_at.size();++i)
			assert(std::chrono::duration_cast<std::chrono::milliseconds>(sent_at[i]-sent_at[i-1]).count()>=90);
	}

	// Deactivation records an in-flight cycle as interrupted without treating
	// an unanswered pending request as a timeout.
	ArpKeepalive interrupted;
	ArpKeepaliveConfig interrupted_config=multi_config; interrupted_config.log_path=std::string(log_path)+".interrupted";
	interrupted.configure(interrupted_config,device,"10.250.137.1","10.250.137.2",peer_mac,true,false,"test",JSON(),ArpKeepalive::Clock::now(),wall+8);
	interrupted.tick(ArpKeepalive::Clock::now(),wall+8);
	assert(number(interrupted.status(ArpKeepalive::Clock::now()),"requests_sent")==1);
	interrupted_config.mode="disabled";
	interrupted.configure(interrupted_config,device,"10.250.137.1","10.250.137.2",peer_mac,true,false,"test",JSON(),ArpKeepalive::Clock::now(),wall+9);
	const auto interrupted_records=interrupted.log()["records"]; bool saw_interrupted=false;
	for(size_t i=0;i<interrupted_records.size();++i) if(interrupted_records[i]["event"].to_string()=="arp_cycle_interrupted") {
		saw_interrupted=true; assert(interrupted_records[i]["requests_sent"].to_number()==1);
		assert(interrupted_records[i]["timeouts"].to_number()==0);
	}
	assert(saw_interrupted);
	// Changing the cycle size during an in-flight request ends that cycle and
	// must not leave the old pending reply blocking the next configured cycle.
	ArpKeepalive reconfigured;
	ArpKeepaliveConfig reconfigured_config=multi_config;
	reconfigured_config.requests_per_cycle=3;
	reconfigured_config.log_path=std::string(log_path)+".reconfigured";
	reconfigured.configure(reconfigured_config,device,"10.250.137.1","10.250.137.2",peer_mac,true,false,"test",JSON(),ArpKeepalive::Clock::now(),wall+10);
	reconfigured.tick(ArpKeepalive::Clock::now(),wall+10);
	assert(number(reconfigured.status(ArpKeepalive::Clock::now()),"requests_sent")==1);
	reconfigured_config.requests_per_cycle=1;
	reconfigured.configure(reconfigured_config,device,"10.250.137.1","10.250.137.2",peer_mac,true,false,"test",JSON(),ArpKeepalive::Clock::now(),wall+11);
	reconfigured.tick(ArpKeepalive::Clock::now(),wall+11);
	assert(number(reconfigured.status(ArpKeepalive::Clock::now()),"requests_sent")==2);
	const auto reconfigured_records=reconfigured.log()["records"]; bool saw_config_interrupt=false;
	for(size_t i=0;i<reconfigured_records.size();++i)
		if(reconfigured_records[i]["event"].to_string()=="arp_cycle_interrupted" && reconfigured_records[i]["reason"].to_string()=="requests per cycle changed") saw_config_interrupt=true;
	assert(saw_config_interrupt);
	// Resetting history during an in-flight multi-request cycle clears the
	// pending request and counters without disabling the active keepalive.
	ArpKeepalive reset_cycle;
	ArpKeepaliveConfig reset_config=multi_config;
	reset_config.requests_per_cycle=5;
	reset_config.log_path=std::string(log_path)+".reset-cycle";
	reset_cycle.configure(reset_config,device,"10.250.137.1","10.250.137.2",peer_mac,true,false,"test",JSON(),ArpKeepalive::Clock::now(),wall+30);
	reset_cycle.tick(ArpKeepalive::Clock::now(),wall+30);
	assert(number(reset_cycle.status(ArpKeepalive::Clock::now()),"requests_sent")==1);
	std::string cycle_reset_error;
	assert(reset_cycle.reset_history(cycle_reset_error));
	const auto after_cycle_reset=reset_cycle.status(ArpKeepalive::Clock::now());
	assert(after_cycle_reset["active"].to_bool());
	assert(number(after_cycle_reset,"requests_sent")==0 && number(after_cycle_reset,"responses_received")==0);
	assert(number(after_cycle_reset,"cycles_completed")==0 && number(after_cycle_reset,"cycle_id")==0);
	reset_cycle.tick(ArpKeepalive::Clock::now(),wall+31);
	assert(number(reset_cycle.status(ArpKeepalive::Clock::now()),"requests_sent")==1);

	// Anomalies mode retains the complete cycle, including its successful
	// request, when a later request in that cycle times out.
	ArpKeepalive anomalies;
	ArpKeepaliveConfig anomaly_config=multi_config; anomaly_config.requests_per_cycle=2;
	anomaly_config.log_level="anomalies"; anomaly_config.log_path=std::string(log_path)+".anomalies";
	std::thread one_reply(reply_expected,peer,peer_mac.c_str(),true,0,nullptr,nullptr);
	anomalies.configure(anomaly_config,device,"10.250.137.1","10.250.137.2",peer_mac,true,false,"test",JSON(),ArpKeepalive::Clock::now(),wall+7);
	deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
	while(std::chrono::steady_clock::now()<deadline && number(anomalies.status(ArpKeepalive::Clock::now()),"cycles_completed")<1) {
		anomalies.tick(ArpKeepalive::Clock::now(),wall+7); std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	one_reply.join();
	const auto anomaly_records=anomalies.log()["records"]; int anomaly_queries=0; bool cycle_summary=false;
	for(size_t i=0;i<anomaly_records.size();++i) {
		if(anomaly_records[i]["event"].to_string()=="arp_query") ++anomaly_queries;
		cycle_summary |= anomaly_records[i]["event"].to_string()=="arp_cycle";
	}
	assert(anomaly_queries==2 && cycle_summary);
	compare_busybox_reference(device, peer, peer_mac);
	return 0;
}
