#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace dns_wire {

struct Response {
	bool valid = false;
	bool success = false;
	bool truncated = false;
	uint16_t rcode = 0;
	uint16_t answers = 0;
};

inline bool append_name(const std::string& name,std::vector<uint8_t>& out) {
	if(name.empty() || name.size()>254 || name.front()=='.') return false;
	size_t start=0;
	while(start<name.size()) {
		size_t end=name.find('.',start);
		if(end==std::string::npos) end=name.size();
		if(end==start) {
			if(end==name.size()-1) break; // optional trailing root dot
			return false;
		}
		size_t length=end-start;
		if(length>63 || name[start]=='-' || name[end-1]=='-') return false;
		for(size_t i=start;i<end;++i)
			if(!((name[i]>='a'&&name[i]<='z')||(name[i]>='A'&&name[i]<='Z')||
			     (name[i]>='0'&&name[i]<='9')||name[i]=='-')) return false;
		out.push_back((uint8_t)length);
		out.insert(out.end(),name.begin()+start,name.begin()+end);
		start=end+1;
	}
	out.push_back(0);
	return out.size()<=255;
}

inline bool build_a_query(const std::string& name,uint16_t id,std::vector<uint8_t>& out) {
	out.clear();
	out={ (uint8_t)(id>>8),(uint8_t)id, 0x01,0x00, 0x00,0x01, 0x00,0x00, 0x00,0x00, 0x00,0x00 };
	if(!append_name(name,out)) { out.clear(); return false; }
	out.insert(out.end(),{0x00,0x01,0x00,0x01}); // QTYPE=A, QCLASS=IN
	return true;
}

inline bool skip_name(const uint8_t* data,size_t size,size_t& offset) {
	while(offset<size) {
		uint8_t length=data[offset++];
		if(length==0) return true;
		if((length&0xc0)==0xc0) {
			if(offset>=size) return false;
			++offset; return true;
		}
		if(length&0xc0 || offset+length>size) return false;
		offset+=length;
	}
	return false;
}

inline Response parse_response(const uint8_t* data,size_t size,uint16_t expected_id) {
	Response out;
	if(!data || size<12) return out;
	uint16_t id=(uint16_t(data[0])<<8)|data[1];
	uint16_t flags=(uint16_t(data[2])<<8)|data[3];
	if(id!=expected_id || !(flags&0x8000)) return out;
	out.valid=true; out.truncated=(flags&0x0200)!=0; out.rcode=flags&0x000f;
	out.answers=(uint16_t(data[6])<<8)|data[7];
	uint16_t questions=(uint16_t(data[4])<<8)|data[5];
	if(questions==0) { out.valid=false; return out; }
	size_t offset=12;
	for(uint16_t i=0;i<questions;++i) {
		if(!skip_name(data,size,offset) || offset+4>size) { out.valid=false; return out; }
		offset+=4;
	}
	for(uint16_t i=0;i<out.answers;++i) {
		if(!skip_name(data,size,offset) || offset+10>size) { out.valid=false; return out; }
		uint16_t rdlength=(uint16_t(data[offset+8])<<8)|data[offset+9];
		offset+=10;
		if(offset+rdlength>size) { out.valid=false; return out; }
		offset+=rdlength;
	}
	out.success=!out.truncated && out.rcode==0 && out.answers>0;
	return out;
}

}
