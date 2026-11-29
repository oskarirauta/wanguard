#include "probes.hpp"
#include "dns_wire.hpp"
#include <cassert>
#include <cerrno>
#include <vector>

static std::vector<uint8_t> response_for(const std::vector<uint8_t>& query,uint16_t flags,uint16_t answers) {
	std::vector<uint8_t> response(query.begin(),query.begin()+12);
	response[2]=(uint8_t)(flags>>8); response[3]=(uint8_t)flags;
	response[6]=(uint8_t)(answers>>8); response[7]=(uint8_t)answers;
	response.insert(response.end(),query.begin()+12,query.end());
	if(answers) response.insert(response.end(),{0xc0,0x0c, 0,1, 0,1, 0,0,0,60, 0,4, 1,2,3,4});
	return response;
}

int main() {
	auto bad_address=icmp_probe("not-an-ip","lo",1);
	assert(!bad_address.available && !bad_address.success && bad_address.error_code==EINVAL);

	auto bad_server=dns_probe("example.com","not-an-ip","lo",1);
	assert(!bad_server.available && !bad_server.success && bad_server.error_code==EINVAL);

	auto bad_name=dns_probe("bad..name","127.0.0.1","",1);
	assert(!bad_name.available && !bad_name.success && bad_name.error_code==EINVAL);

	std::vector<uint8_t> query;
	assert(dns_wire::build_a_query("example.com.",0x1234,query));
	assert(query.size()==29 && query[0]==0x12 && query[1]==0x34);
	assert(query[2]==1 && query[5]==1 && query[query.size()-4]==0 && query.back()==1);
	assert(!dns_wire::build_a_query("bad..name",1,query));
	assert(!dns_wire::build_a_query("-bad.example",1,query));
	assert(!dns_wire::build_a_query(std::string(64,'a')+".example",1,query));
	assert(dns_wire::build_a_query("example.com",0x1234,query));

	auto good=response_for(query,0x8180,1);
	auto parsed=dns_wire::parse_response(good.data(),good.size(),0x1234);
	assert(parsed.valid && parsed.success && parsed.answers==1 && parsed.rcode==0);
	auto nx=response_for(query,0x8183,0);
	parsed=dns_wire::parse_response(nx.data(),nx.size(),0x1234);
	assert(parsed.valid && !parsed.success && parsed.rcode==3);
	parsed=dns_wire::parse_response(good.data(),good.size(),0x1235);
	assert(!parsed.valid);
	good.pop_back();
	parsed=dns_wire::parse_response(good.data(),good.size(),0x1234);
	assert(!parsed.valid);
	auto tc=response_for(query,0x8380,1);
	parsed=dns_wire::parse_response(tc.data(),tc.size(),0x1234);
	assert(parsed.valid && parsed.truncated && !parsed.success);
}
