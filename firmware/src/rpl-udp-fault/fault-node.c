/*
 * Nodes 1, 11, 21 and so on are RPL roots, each of its own network, and print
 * what they receive. The others send their root a numbered message every five
 * seconds. The line "overflow" on the console makes a node recurse until its
 * stack is full. After the reboot, the first message of the node tells the
 * root about the fault.
 */
#include "contiki.h"
#include "fault-report.h"
#include "dev/serial-line.h"
#include "net/routing/routing.h"
#include "net/ipv6/simple-udp.h"
#include "sys/node-id.h"
#ifdef CONTIKI_TARGET_NRF
#include "uarte-arch.h"
#endif
#include <stdio.h>
#include <string.h>

#define UDP_PORT  8765
#define INTERVAL  (5 * CLOCK_SECOND)

static struct simple_udp_connection connection;

PROCESS(fault_node_process, "Fault node");
AUTOSTART_PROCESSES(&fault_node_process);
/*---------------------------------------------------------------------------*/
static void
receive(struct simple_udp_connection *c, const uip_ipaddr_t *sender,
        uint16_t sender_port, const uip_ipaddr_t *receiver,
        uint16_t receiver_port, const uint8_t *data, uint16_t datalen)
{
  printf("Root received: %.*s\n", (int)datalen, (const char *)data);
}
/*---------------------------------------------------------------------------*/
/* The addition after the call keeps it from becoming a loop. */
static int __attribute__((noinline))
recurse(int depth)
{
  volatile int local[8];

  local[depth & 7] = depth;
  return depth > 1000000 ? depth : recurse(depth + 1) + local[(depth + 1) & 7];
}
/*---------------------------------------------------------------------------*/
static void
send_message(void)
{
  static bool reported;
  static unsigned count;
  const fault_report_t *report = fault_report_get();
  uip_ipaddr_t root;
  char text[64];

  if(!NETSTACK_ROUTING.node_is_reachable() ||
     !NETSTACK_ROUTING.get_root_ipaddr(&root)) {
    printf("No route yet\n");
    return;
  }
  if(report != NULL && !reported) {
    reported = true;
    snprintf(text, sizeof(text), "fault report from node %u, CFSR 0x%lx, in '%s'",
             node_id, (unsigned long)report->cfsr, report->process);
  } else {
    snprintf(text, sizeof(text), "message %u from node %u", ++count, node_id);
  }
  simple_udp_sendto(&connection, text, strlen(text), &root);
}
/*---------------------------------------------------------------------------*/
PROCESS_THREAD(fault_node_process, ev, data)
{
  static struct etimer timer;

  PROCESS_BEGIN();

#ifdef CONTIKI_TARGET_NRF
  /* The nrf platform reads the console only when it is built with the shell. */
  uarte_set_input(serial_line_input_byte);
#endif

  simple_udp_register(&connection, UDP_PORT, NULL, UDP_PORT, receive);
  if(node_id % 10 == 1) {
    NETSTACK_ROUTING.root_start();
  } else {
    etimer_set(&timer, INTERVAL);
  }

  while(1) {
    PROCESS_WAIT_EVENT();
    if(ev == PROCESS_EVENT_TIMER && data == &timer) {
      send_message();
      etimer_reset(&timer);
    } else if(ev == serial_line_event_message &&
              strcmp(data, "overflow") == 0) {
      printf("Filling the stack\n");
      printf("Survived: %d\n", recurse(0));
    }
  }

  PROCESS_END();
}
/*---------------------------------------------------------------------------*/
