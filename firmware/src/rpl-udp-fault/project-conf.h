#ifndef PROJECT_CONF_H_
#define PROJECT_CONF_H_

/* Save a report on a fault, and reboot. */
#define FAULT_REPORT_CONF_ENABLE 1
/* A stack overflow is a fault, and so is running code in RAM. */
#define STACK_GUARD_CONF_ENABLE  1
#define RAM_NOEXEC_CONF_ENABLE   1

#endif /* PROJECT_CONF_H_ */
