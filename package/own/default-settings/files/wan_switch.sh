#!/bin/sh
#!/bin/sh
[ "${INTERFACE}" = "wan1" ] || [ "${INTERFACE}" = "wan2" ] || [ "${INTERFACE}" = "wan3" ] || [ "${INTERFACE}" = "wan4" ] || exit 0
mwan3_policy=wan1_2_wan3_4
chinatelecom="wan1wan2"
chinamobile="wan3wan4"
ctipset=cnnocmcc
ctipset6=cnnocmccv6
cmipset=cmcc
cmipset6=cmccv6

if [ $(echo $chinatelecom | grep -c ${INTERFACE} ) = "1" ]; then
	isp_interface=chinatelecom
elif [ $(echo $chinamobile | grep -c ${INTERFACE} ) = "1" ]; then
	isp_interface=chinamobile
else
	logger -t "mwan3-policy-sw" "Something wrong."
fi

if [ "${ACTION}" = "ifup" ]; then
	case $isp_interface in
		chinatelecom)
		if [ $(iptables -t mangle -w -S | grep mwan3_policy_$mw3_policy | grep -c "${INTERFACE} 1") != "0" ] || [ $(iptables -t mangle -w -S | grep mwan3_policy_$mw3_policy | grep -c "$(echo $chinatelecom | sed 's/'${INTERFACE}'//') 1") != "0" ]; then
			logger -t "mwan3-policy-sw" "ChinaTelecom ($(echo ${INTERFACE} | tr a-z A-Z)) detected, checking DNS and IPSET stauts ..."
			if [ $(uci show unbound.@zone[0].server | grep -c 112.4.0.55) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaMobile DNS removed detected, exiting ... "
			else
				logger -t "mwan3-policy-sw" "Removing ChinaMobile DNS ..."
				uci del_list unbound.@zone[0].server=112.4.0.55
				uci del_list unbound.@zone[0].server=221.131.143.69
				uci del_list unbound.@zone[0].server=223.6.6.6
				uci del_list unbound.@zone[0].server=114.114.115.115
				uci del_list unbound.@zone[0].server=2409:8020:2000::88
				uci del_list unbound.@zone[0].server=2409:8020:2000::8
				uci commit unbound
				/etc/init.d/unbound restart
			fi
			if [ $(uci show unbound.@zone[0].server | grep -c 218.4.4.4) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaTelecom DNS removed detected, adding ChinaTelecom DNS ..."
				uci add_list unbound.@zone[0].server=218.4.4.4
				uci add_list unbound.@zone[0].server=218.2.2.2
				uci add_list unbound.@zone[0].server=223.5.5.5
				uci add_list unbound.@zone[0].server=114.114.114.114
				uci add_list unbound.@zone[0].server=240e:5a::6666
				uci add_list unbound.@zone[0].server=240e:5b::6666
				uci commit unbound
				/etc/init.d/unbound restart
			else
				logger -t "mwan3-policy-sw" "ChinaTelecom DNS existed detected, exiting ..."
			fi
			if [ $(ipset save $ctipset | grep -c 103.110.92.0/22) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv4 removed detected, adding ChinaTelecom IPSETv4 ..."
				ipset -! restore < /tmp/cnnocmcc.txt
			else
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv4 existed detected, exiting ..."
			fi
			if [ $(ipset save $ctipset6 | grep -c 2001:250::/35) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv6 removed detected, adding ChinaTelecom IPSETv6 ..."
				ipset -! restore < /tmp/cnnocmccv6.txt
			else
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv6 existed detected, exiting ..."
			fi
		else
			logger -t "mwan3-policy-sw" "ChinaTelecom interface ($(echo ${INTERFACE} | tr a-z A-Z)) up but the policies are not ready ..."            
		fi
		;;
		chinamobile)
		if [ $(iptables -t mangle -w -S | grep mwan3_policy_$mw3_policy | grep -c "${INTERFACE} 1") != "0" ] && [ $(iptables -t mangle -w -S | grep mwan3_policy_$mw3_policy | grep -c "wan1 1") = "0" ] && [ $(iptables -t mangle -w -S | grep mwan3_policy_$mw3_policy | grep -c "wan2 1") = "0" ]; then
			logger -t "mwan3-policy-sw" "ChinaMobile interface ($(echo ${INTERFACE} | tr a-z A-Z)) up and ChinaMobile policies detected, checking DNS and IPSET status ..."
			if [ $(uci show unbound.@zone[0].server | grep -c 218.4.4.4) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaTelecom DNS removeded detected, exiting ... "
			else
				logger -t "mwan3-policy-sw" "Removing ChinaTelecom DNS ..."
				uci del_list unbound.@zone[0].server=218.4.4.4
				uci del_list unbound.@zone[0].server=218.2.2.2
				uci del_list unbound.@zone[0].server=223.5.5.5
				uci del_list unbound.@zone[0].server=114.114.114.114
				uci del_list unbound.@zone[0].server=240e:5a::6666
				uci del_list unbound.@zone[0].server=240e:5b::6666
				uci commit unbound
				/etc/init.d/unbound restart
			fi
			if [ $(ipset save $cmipset | grep -c 36.128.0.0/10) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaMobile IPSETv4 removed detected, adding ChinaMobile IPSETv4 ..."
				ipset -! restore < /tmp/cmcc.txt
			else
				logger -t "mwan3-policy-sw" "ChinaMobile IPSETv4 existed detected, exiting ..."
			fi
			if [ $(ipset save $cmipset6 | grep -c 2001:e80::/32) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaMobile IPSETv6 removed detected, adding ChinaMobile IPSETv6 ..."
				ipset -! restore < /tmp/cmccv6.txt
			else
				logger -t "mwan3-policy-sw" "ChinaMobile IPSETv6 removed detected, exiting ..."
			fi
			if [ $(ipset save $ctipset | grep -c 103.110.92.0/22) != "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv4 existed detected, removing ChinaTelecom IPSETv4 ..."
				ipset -! flush cnnocmcc
			else
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv4 removed detected, exiting ..."
			fi
			if [ $(ipset save $ctipset6 | grep -c 2001:250::/35) != "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv6 existed detected, removing ChinaTelecom IPSETv6 ..."
				ipset -! flush cnnocmccv6
			else
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv6 removed detected, exiting ..."
			fi
		else
			logger -t "mwan3-policy-sw" "ChinaMobile interface ($(echo ${INTERFACE} | tr a-z A-Z)) up but ChinaTelecom policies detected, checking DNS and IPSET status ..."
			if [ $(uci show unbound.@zone[0].server | grep -c 112.4.0.55) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaMobile DNS removed detected, exiting ... "
			else
				logger -t "mwan3-policy-sw" "ChinaMobile DNS existed detected, removing ChinaMobile DNS ..."
				uci del_list unbound.@zone[0].server=112.4.0.55
				uci del_list unbound.@zone[0].server=221.131.143.69
				uci del_list unbound.@zone[0].server=223.6.6.6
				uci del_list unbound.@zone[0].server=114.114.115.115
				uci del_list unbound.@zone[0].server=2409:8020:2000::88
				uci del_list unbound.@zone[0].server=2409:8020:2000::8
				uci commit unbound
				/etc/init.d/unbound restart
			fi
			if [ $(uci show unbound.@zone[0].server | grep -c 218.4.4.4) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaTelecom DNS removed detected, adding ChinaTelecom DNS ..."
				uci add_list unbound.@zone[0].server=218.4.4.4
				uci add_list unbound.@zone[0].server=218.2.2.2
				uci add_list unbound.@zone[0].server=223.5.5.5
				uci add_list unbound.@zone[0].server=114.114.114.114
				uci add_list unbound.@zone[0].server=240e:5a::6666
				uci add_list unbound.@zone[0].server=240e:5b::6666
				uci commit unbound
				/etc/init.d/unbound restart
			else
				logger -t "mwan3-policy-sw" "ChinaTelecom DNS existed detected, exiting ..."
			fi
			if [ $(ipset save $ctipset | grep -c 103.110.92.0/22) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv4 removed detected, adding ChinaTelecom IPSETv4 ..."
				ipset -! restore < /tmp/cnnocmcc.txt
			else
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv4 existed detected, exiting ..."
			fi
			if [ $(ipset save $ctipset6 | grep -c 2001:250::/35) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv6 removed detected, adding ChinaTelecom IPSETv6 ..."
				ipset -! restore < /tmp/cnnocmccv6.txt
			else
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv6 existed detected, exiting ..."
			fi
			if [ $(ipset save $cmipset | grep -c 36.128.0.0/10) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaMobile IPSETv4 removed detected, adding ChinaMobile IPSETv4 ..."
				ipset -! restore < /tmp/cmcc.txt
			else
				logger -t "mwan3-policy-sw" "ChinaMobile IPSETv4 existed detected, exiting ..."
			fi
			if [ $(ipset save $cmipset6 | grep -c 2001:e80::/32) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaMobile IPSETv6 removed detected, adding ChinaMobile IPSETv6 ..."
				ipset -! restore < /tmp/cmccv6.txt
			else
				logger -t "mwan3-policy-sw" "ChinaMobile IPSETv6 existed detected, exiting ..."
			fi
		fi
		;;
	esac
fi

if [ "${ACTION}" = "ifdown" ]; then
	case $isp_interface in
		chinatelecom)
		if [ $(iptables -t mangle -w -S | grep mwan3_policy_$mw3_policy | grep -c "$(echo $chinatelecom | sed 's/'${INTERFACE}'//') 1") != "0" ]; then
			logger -t "mwan3-policy-sw" "ChinaTelecom interface ($(echo ${INTERFACE} | tr a-z A-Z)) down but another ChinaTelecom interface is still online, ChinaTelecom policies should still working, exiting ..."
		elif [ $(iptables -t mangle -w -S | grep mwan3_policy_$mw3_policy | grep -c "wan3 1") != "0" ] || [ $(iptables -t mangle -w -S | grep mwan3_policy_$mw3_policy | grep -c "wan4 1") != "0" ]; then
			logger -t "mwan3-policy-sw" "All ChinaTelecom interfaces are down, but ChinaMobile interfaces are online, checking DNS and IPSET status ..."
			if [ $(uci show unbound.@zone[0].server | grep -c 112.4.0.55) = "0" ]; then
				logger -t "mwan3-policy-sw" "Adding ChinaMobile DNS ... "
				uci add_list unbound.@zone[0].server=112.4.0.55
				uci add_list unbound.@zone[0].server=221.131.143.69
				uci add_list unbound.@zone[0].server=223.6.6.6
				uci add_list unbound.@zone[0].server=114.114.115.115
				uci add_list unbound.@zone[0].server=2409:8020:2000::88
				uci add_list unbound.@zone[0].server=2409:8020:2000::8
				uci commit unbound
				/etc/init.d/unbound restart
			else
				logger -t "mwan3-policy-sw" "ChinaMobile DNS existed detected, exiting ..."
			fi
			if [ $(uci show unbound.@zone[0].server | grep -c 218.4.4.4) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaTelecom DNS removed detected, exiting ... "
			else
				logger -t "mwan3-policy-sw" "Removing ChinaTelecom DNS ..."
				uci del_list unbound.@zone[0].server=218.4.4.4
				uci del_list unbound.@zone[0].server=218.2.2.2
				uci del_list unbound.@zone[0].server=223.5.5.5
				uci del_list unbound.@zone[0].server=114.114.114.114
				uci del_list unbound.@zone[0].server=240e:5a::6666
				uci del_list unbound.@zone[0].server=240e:5b::6666
				uci commit unbound
				/etc/init.d/unbound restart
			fi
			if [ $(ipset save $ctipset | grep -c 103.110.92.0/22) != "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv4 existed detected, removing ChinaTelecom IPSETv4 ..."
				ipset -! flush cnnocmcc
			else
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv4 removed detected, exiting ..."
			fi
			if [ $(ipset save $ctipset6 | grep -c 2001:250::/35) != "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv6 existed detected, removing ChinaTelecom IPSETv6 ..."
				ipset -! flush cnnocmccv6
			else
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv6 removed detected, exiting ..."
			fi
			if [ $(ipset save $cmipset | grep -c 36.128.0.0/10) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaMobile IPSETv4 removed detected, adding ChinaMobile IPSETv4 ..."
				ipset -! restore < /tmp/cmcc.txt
			else
				logger -t "mwan3-policy-sw" "ChinaMobile IPSETv4 existed detected, exiting ..."
			fi
			if [ $(ipset save $cmipset6 | grep -c 2001:e80::/32) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaMobile IPSETv6 removed detected, adding ChinaMobile IPSETv6 ..."
				ipset -! restore < /tmp/cmccv6.txt
			else
				logger -t "mwan3-policy-sw" "ChinaMobile IPSETv6 existed detected, exiting ..."
			fi
		else
			logger -t "mwan3-policy-sw" "All interfaces are offline ..."
		fi
		;;
		chinamobile)
		if [ $(iptables -t mangle -w -S | grep mwan3_policy_$mw3_policy | grep -c "wan1 1" ) != "0" ] || [ $(iptables -t mangle -w -S | grep mwan3_policy_$mw3_policy | grep -c "wan2 1") != "0" ]; then
			logger -t "mwan3-policy-sw" "ChinaMobile interface ($(echo ${INTERFACE} | tr a-z A-Z)) offline but ChinaTelecom interfaces are still online, checking DNS and IPSET status ..."
			if [ $(uci show unbound.@zone[0].server | grep -c 218.4.4.4) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaTelecom DNS removed detected, adding ChinaTelecom DNS ..."
				uci add_list unbound.@zone[0].server=218.4.4.4
				uci add_list unbound.@zone[0].server=218.2.2.2
				uci add_list unbound.@zone[0].server=223.5.5.5
				uci add_list unbound.@zone[0].server=114.114.114.114
				uci add_list unbound.@zone[0].server=240e:5a::6666
				uci add_list unbound.@zone[0].server=240e:5b::6666
				uci commit unbound
				/etc/init.d/unbound restart
			else
				logger -t "mwan3-policy-sw" "ChinaTelecom DNS existed detected, exiting ..."
			fi
			if [ $(ipset save $ctipset | grep -c 103.110.92.0/22) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv4 removed detected, adding ChinaTelecom IPSETv4 ..."
				ipset -! restore < /tmp/cnnocmcc.txt
			else
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv4 existed detected, exiting ..."
			fi
			if [ $(ipset save $ctipset6 | grep -c 2001:250::/35) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv6 removed detected, adding ChinaTelecom IPSETv6 ..."
				ipset -! restore < /tmp/cnnocmccv6.txt
			else
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv6 existed detected, exiting ..."
			fi
			if [ $(iptables -t mangle -w -S | grep mwan3_policy_$mw3_policy | grep -c "$(echo $chinamobile | sed 's/'${INTERFACE}'//') 1") = "0" ] ; then
				logger -t "mwan3-policy-sw" "ChinaMobile interfaces are all offline, checking IPSET status ..."
				if [ $(ipset save $cmipset | grep -c 36.128.0.0/10) != "0" ]; then
					logger -t "mwan3-policy-sw" "ChinaMobile IPSETv4 existed detected, removing ChinaMobile IPSETv4 ..."
					ipset -! flush cmcc
				else
					logger -t "mwan3-policy-sw" "ChinaMobile IPSETv4 removed detected, exiting ..."
				fi
				if [ $(ipset save $cmipset6 | grep -c 2001:e80::/32) != "0" ]; then
					logger -t "mwan3-policy-sw" "ChinaMobile IPSETv6 existed detected, removing ChinaMobile IPSETv6 ..."
					ipset -! flush cmccv6
				else
					logger -t "mwan3-policy-sw" "ChinaMobile IPSETv6 removed detected exiting ..."
				fi
			else
				logger -t "mwan3-policy-sw" "Another ChinaMobile interface is still online, exiting ..."
			fi
		elif [ $(iptables -t mangle -w -S | grep mwan3_policy_$mw3_policy | grep -c "$(echo $chinamobile | sed 's/'${INTERFACE}'//') 1") != "0" ] ; then
			logger -t "mwan3-policy-sw" "All ChinaTelecom interfaces are offline, but ChinaMobile interfaces are online, checking DNS and IPSET status ..."
			if [ $(uci show unbound.@zone[0].server | grep -c 112.4.0.55) = "0" ]; then
				logger -t "mwan3-policy-sw" "Adding ChinaMobile DNS ... "
				uci add_list unbound.@zone[0].server=112.4.0.55
				uci add_list unbound.@zone[0].server=221.131.143.69
				uci add_list unbound.@zone[0].server=223.6.6.6
				uci add_list unbound.@zone[0].server=114.114.115.115
				uci add_list unbound.@zone[0].server=2409:8020:2000::88
				uci add_list unbound.@zone[0].server=2409:8020:2000::8
				uci commit unbound
				/etc/init.d/unbound restart
			else
				logger -t "mwan3-policy-sw" "ChinaMobile DNS removed detected, exiting ..."
			fi
			if [ $(uci show unbound.@zone[0].server | grep -c 218.4.4.4) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaTelecom DNS removed detected, exiting ... "
			else
				logger -t "mwan3-policy-sw" "Removing ChinaTelecom DNS ..."
				uci del_list unbound.@zone[0].server=218.4.4.4
				uci del_list unbound.@zone[0].server=218.2.2.2
				uci del_list unbound.@zone[0].server=223.5.5.5
				uci del_list unbound.@zone[0].server=114.114.114.114
				uci del_list unbound.@zone[0].server=240e:5a::6666
				uci del_list unbound.@zone[0].server=240e:5b::6666
				uci commit unbound
				/etc/init.d/unbound restart
			fi
			if [ $(ipset save $ctipset | grep -c 103.110.92.0/22) != "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv4 existed detected, removing ChinaTelecom IPSETv4 ..."
				ipset -! flush cnnocmcc
			else
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv4 removed detected, exiting ..."
			fi
			if [ $(ipset save $ctipset6 | grep -c 2001:250::/35) != "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv6 existed detected, removing ChinaTelecom IPSETv6 ..."
				ipset -! flush cnnocmccv6
			else
				logger -t "mwan3-policy-sw" "ChinaTelecom IPSETv6 removed detected exiting ..."
			fi
			if [ $(ipset save $cmipset | grep -c 36.128.0.0/10) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaMobile IPSETv4 removed detected, adding ChinaMobile IPSETv4 ..."
				ipset -! restore < /tmp/cmcc.txt
			else
				logger -t "mwan3-policy-sw" "ChinaMobile IPSETv4 existed detected, exiting ..."
			fi
			if [ $(ipset save $cmipset6 | grep -c 2001:e80::/32) = "0" ]; then
				logger -t "mwan3-policy-sw" "ChinaMobile IPSETv6 removed detected, adding ChinaMobile IPSETv6 ..."
				ipset -! restore < /tmp/cmccv6.txt
			else
				logger -t "mwan3-policy-sw" "ChinaMobile IPSETv6 existed detected, exiting ..."
			fi
		else
			logger -t "mwan3-policy-sw" "All interfaces are offline ..."
		fi
		;;
	esac
fi 

        





if [ "${ACTION}" = "ifup" ]; then
	if [ "${INTERFACE}" = "wan1" ] || [ "${INTERFACE}" = "wan2" ]; then
		logger -t "mwan3-policy-sw" "$(echo ${INTERFACE} | tr a-z A-Z) is up "
		if [ $(uci show unbound.@zone[0].server | grep -c 112.4.0.55) = "1" ]; then
			logger -t "mwan3-policy-sw" "ChinaMobile IPv4 DNS is already blocked, exiting ... "
		else
			logger -t "mwan3-policy-sw" "Blocking ChinaMobile IPv4 DNS ..."
			iptables -I OUTPUT -m set --match-set cmdns dst -p udp --dport 53 -j DROP
		fi

		if [ $(ip6tables -L |grep -c cmdns6) = "1" ]; then
			logger -t "mwan3-policy-sw" "ChinaMobile IPv6 DNS is already blocked, exiting ... "
		else
			logger -t "mwan3-policy-sw" "Blocking ChinaMobile IPv6 DNS ..."
			ip6tables -I OUTPUT -m set --match-set cmdns6 dst -p udp --dport 53 -j DROP
		fi
	fi
fi

if [ "${ACTION}" = "ifdown" ] ; then
	case ${INTERFACE} in
	wan1)
		logger -t "mwan3-policy-sw" "WAN1 offline detected, checking another wan status ..."
		if [ $(mwan3 interfaces |grep -c "wan2 is online") = "1" ]; then
			logger -t "mwan3-policy-sw" "WAN2 is still online, ChinaNet DNS should still working."
		else
			logger -t "mwan3-policy-sw" "WAN2 offline detected, unblocking ChinaMoblie DNS ..."
			if [ $(uci show unbound.@zone[0].server | grep -c 112.4.0.55) = "1" ]; then
				logger -t "mwan3-policy-sw" "Unblocking ChinaMobile IPv4 DNS ... "
				iptables -D OUTPUT -m set --match-set cmdns dst -p udp --dport 53 -j DROP
			else
				logger -t "mwan3-policy-sw" "ChinaMobile IPv4 DNS is already unblocked, exiting ..."
			fi
			if [ $(ip6tables -L |grep -c cmdns6) = "1" ]; then
				logger -t "mwan3-policy-sw" "Unblocking ChinaMobile IPv6 DNS ... "
				ipt6ables -D OUTPUT -m set --match-set cmdns6 dst -p udp --dport 53 -j DROP
			else
				logger -t "mwan3-policy-sw" "ChinaMobile IPv6 DNS is already unblocked, exiting ..."
			fi
		fi
    ;;
	wan2)
		logger -t "mwan3-policy-sw" "WAN2 offline detected, checking another wan status ..."
		if [ $(mwan3 interfaces |grep -c "wan1 is online") = "1" ]; then
			logger -t "mwan3-policy-sw" "WAN1 is still online, ChinaNet DNS should still working."
		else
			logger -t "mwan3-policy-sw" "WAN1 offline detected, unblocking ChinaMoblie DNS ..."
			if [ $(uci show unbound.@zone[0].server | grep -c 112.4.0.55) = "1" ]; then
				logger -t "mwan3-policy-sw" "Unblocking ChinaMobile IPv4 DNS ... "
				iptables -D OUTPUT -m set --match-set cmdns dst -p udp --dport 53 -j DROP
			else
				logger -t "mwan3-policy-sw" "ChinaMobile IPv4 DNS is already unblocked, exiting ..."
			fi
			if [ $(ip6tables -L |grep -c cmdns6) = "1" ]; then
				logger -t "mwan3-policy-sw" "Unblocking ChinaMobile IPv6 DNS ... "
				ipt6ables -D OUTPUT -m set --match-set cmdns6 dst -p udp --dport 53 -j DROP
			else
				logger -t "mwan3-policy-sw" "ChinaMobile IPv6 DNS is already unblocked, exiting ..."
			fi
		fi
	;;
	esac
fi

mwan3 policies | grep -A 2 -m 1 wan1_2_wan3_4 | sed 1d
mwan3 interfaces | sed '/_6/d' | sed '/^$/d' | head -n -2

iptables -t mangle -w -S | grep mwan3_policy_wan1_2_wan3_4 | grep -c "wan2 1"
