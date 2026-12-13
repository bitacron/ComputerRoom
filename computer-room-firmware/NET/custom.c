// STM32 标准外设库
#include "stm32f10x.h"

// ESP8266 网络驱动
#include "esp8266.h"

// MQTT 客户端接口与协议封装
#include "custom.h"
#include "mqttkit.h"

// 串口调试与延时支持
#include "usart.h"
#include "delay.h"

// C 标准库
#include <string.h>
#include <stdio.h>
#include "cJSON.h"

#include "actuators.h"
#include "control.h"

#define DEVICEID            "stm32_01"
#define MQTT_USERNAME       ""
#define MQTT_PASSWORD       ""
#define MQTT_KEEP_ALIVE     60
#define MQTT_WILL_MSG       "{\"dev\":\"stm32_01\",\"online\":0}"

extern unsigned char esp8266_buf[2048];

/*******************************************************************************
* 函数名：MQTT_Client_DevLink
* 描述  ：连接 MQTT 服务器。CONNECT 报文携带遗嘱消息，异常断线时由服务器发布 online:0。
* 输入  ：无
* 输出  ：0-连接成功，1-连接失败
*******************************************************************************/
_Bool MQTT_Client_DevLink(void)
{
	MQTT_PACKET_STRUCTURE mqttPacket = {NULL, 0, 0, 0};	// MQTT 报文缓冲区
	unsigned char *dataPtr;
	char will_topic[48];
	_Bool status = 1;

	UsartPrintf(USART_DEBUG,
		"Mqtt_Client_DevLink----USERNAME: %s,	PASSWORD: %s,	DEVICEID:%s	--- connecting....\r\n",
		MQTT_USERNAME, MQTT_PASSWORD, DEVICEID);
	sprintf(will_topic, "room/%s/status", DEVICEID);
	/* CONNECT 报文携带遗嘱，设备异常断线后由服务器保留发布 online:0。 */
	if (MQTT_PacketConnect(MQTT_USERNAME, MQTT_PASSWORD, DEVICEID, MQTT_KEEP_ALIVE, 1, MQTT_QOS_LEVEL0,
						will_topic, MQTT_WILL_MSG, 1, &mqttPacket) == 0)
	{
		ESP8266_SendData(mqttPacket._data, mqttPacket._len);	// 发送 MQTT CONNECT 报文

		dataPtr = ESP8266_GetIPD(250);	// 等待 CONNACK
		if (dataPtr != NULL)
		{
			if (MQTT_UnPacketRecv(dataPtr) == MQTT_PKT_CONNACK)
			{
				switch (MQTT_UnPacketConnectAck(dataPtr))
				{
					  // 连接成功
						case 0: UsartPrintf(USART_DEBUG, "Tips:\tMQTT connection accepted\r\n"); status = 0; break;
					  // 协议版本不受支持
						case 1: UsartPrintf(USART_DEBUG, "WARN:\tMQTT connection refused: Unacceptable protocol version\r\n"); break;
					  // 客户端标识符被拒绝
						case 2: UsartPrintf(USART_DEBUG, "WARN:\tMQTT connection refused: Client ID rejected\r\n"); break;
					  // 	服务器不可用
						case 3: UsartPrintf(USART_DEBUG, "WARN:\tMQTT connection refused: Server unavailable\r\n"); break;
					  // 用户名或密码错误
						case 4: UsartPrintf(USART_DEBUG, "WARN:\tMQTT connection refused: Bad username or password\r\n"); break;
					  // 	未获授权
						case 5: UsartPrintf(USART_DEBUG, "WARN:\tMQTT connection refused: Not authorized\r\n"); break;
					  // 未知的 MQTT 连接响应
						default: UsartPrintf(USART_DEBUG, "ERR:\tInvalid or unknown MQTT CONNACK response\r\n"); break;
				}
			}
		}

		MQTT_DeleteBuffer(&mqttPacket);	// 释放 MQTT 报文缓冲区
	}
	else
	{
		UsartPrintf(USART_DEBUG, "WARN:	MQTT_PacketConnect Failed\r\n");
	}

	return status;
}

extern uint8_t humi;
extern uint8_t temp;
extern uint16_t gasPPM;
extern uint8_t gasDig;
extern uint8_t ldrDig;
extern uint8_t ldrPer;
extern uint8_t flameDig;
extern uint8_t flamePer;
extern uint8_t leakDig;
extern uint8_t leakPer;
extern uint8_t alarmFlag;
extern uint8_t coolingFan;
extern uint8_t led;
extern uint8_t heater;
extern uint8_t humidifier;
extern uint8_t dehumidifyingFan;
extern volatile uint8_t report_asap;

static volatile uint8_t cmd_ack_pending = 0;
static char pending_ack_cmd_id[24];
static char pending_ack_act[24];
static int pending_ack_val;
static int pending_ack_result;

/*******************************************************************************
* 函数名：MQTT_Client_FillBuf
* 描述  ：生成设备状态 JSON；无法取得时间时，measureTime 使用 0000-00-00 00:00:00。
* 输入  ：buf-输出缓冲区，调用方应保证容量不少于 512 字节
* 输出  ：JSON 数据长度
*******************************************************************************/
unsigned short MQTT_Client_FillBuf(char *buf)
{
	char measure_time[24];

	/* 获取测量时间；校时失败时使用明确的占位时间。 */
	if (ESP8266_GetTime(measure_time, sizeof(measure_time)) != 0)
	{
		snprintf(measure_time, sizeof(measure_time), "0000-00-00 00:00:00");
	}

	coolingFan = CoolingFan_GetState();
	led = Led_GetState();
	heater = Heater_GetState();
	humidifier = Humidifier_GetState();
	dehumidifyingFan = DehumidifyingFan_GetState();
	snprintf(buf, 512,
		"{\"dev\":\"" DEVICEID "\",\"temp\":%d,\"humi\":%d,\"gasPPM\":%d,\"gasDig\":%d,\"ldrDig\":%d,\"ldrPer\":%d,\"flameDig\":%d,\"flamePer\":%d,\"leakDig\":%d,\"leakPer\":%d,\"alarm\":%d,\"coolingFan\":%d,\"led\":%d,\"heater\":%d,\"humidifier\":%d,\"dehumidifyingFan\":%d,\"mode\":%d,\"measureTime\":\"%s\"}",
		temp, humi, gasPPM, gasDig, ldrDig, ldrPer, flameDig, flamePer, leakDig, leakPer, alarmFlag, coolingFan, led, heater, humidifier, dehumidifyingFan, Control_GetMode(), measure_time);
	return strlen(buf);
}

/*******************************************************************************
* 函数名：MQTT_Client_SendData
* 描述  ：向 room/{id}/report 主题上报传感器数据和执行器状态
* 输入  ：无
* 输出  ：无
*******************************************************************************/
void MQTT_Client_SendData(void)
{
	MQTT_PACKET_STRUCTURE mqttPacket = {NULL, 0, 0, 0};
	static char buf[512];
	char topic[64];
	short body_len = 0, i = 0;

	UsartPrintf(USART_DEBUG, "Tips:	MQTT_Client_SendData-MQTT\r\n");
	memset(buf, 0, sizeof(buf));
	sprintf(topic, "room/%s/report", DEVICEID);

	body_len = MQTT_Client_FillBuf(buf);
	UsartPrintf(USART_DEBUG, "topic=%s, len=%u, mode=%u\r\n", topic, (unsigned int)body_len, (unsigned int)Control_GetMode());
	if (body_len)
	{
		if (MQTT_PacketSaveData(topic, body_len, NULL, 5, &mqttPacket) == 0)	// 生成 PUBLISH 报文头
		{
			for (; i < body_len; i++)
			{
				mqttPacket._data[mqttPacket._len++] = buf[i];
			}
			UsartPrintf(USART_DEBUG, "ESP8266_SendData\r\n");
			ESP8266_SendData(mqttPacket._data, mqttPacket._len);	// 通过 ESP8266 发送报文
			MQTT_DeleteBuffer(&mqttPacket);
		}
		else
		{
			UsartPrintf(USART_DEBUG, "WARN:EDP_NewBuffer Failed\r\n");
		}
	}
}

/*******************************************************************************
* 函数名：MQTT_Client_SendOnline
* 描述  ：向设备状态主题发布上线消息，并保留该消息供新订阅者获取
* 输入  ：无
* 输出  ：无
*******************************************************************************/
void MQTT_Client_SendOnline(void)
{
	MQTT_PACKET_STRUCTURE mqttPacket = {NULL, 0, 0, 0};
	char buf[160];
	char topic[48];
	short body_len = 0;

	UsartPrintf(USART_DEBUG, "Tips: MQTT_Client_SendOnline\r\n");
	sprintf(topic, "room/%s/status", DEVICEID);
	body_len = snprintf(buf, sizeof(buf),
		"{\"dev\":\"%s\",\"online\":1,\"product\":\"room\",\"name\":\"%s\"}",
		DEVICEID, DEVICEID);
	UsartPrintf(USART_DEBUG, "topic: %s, payload: %s\r\n", topic, buf);

	if (body_len > 0 && body_len < (short)sizeof(buf))
	{
		/* retain=1：保留在线状态；异常断线时由遗嘱消息覆盖为 online:0。 */
		if (MQTT_PacketPublish(MQTT_PUBLISH_ID, topic, buf, (uint32)body_len,
				MQTT_QOS_LEVEL0, 1, 1, &mqttPacket) == 0)
		{
			ESP8266_SendData(mqttPacket._data, mqttPacket._len);
			MQTT_DeleteBuffer(&mqttPacket);
		}
		else
		{
			UsartPrintf(USART_DEBUG, "WARN: MQTT_PacketPublish Online Failed\r\n");
		}
	}
}

/*******************************************************************************
* 函数名：MQTT_Client_Publish
* 描述  ：向指定主题发布消息
* 输入  ：topic-目标主题，msg-消息内容
* 输出  ：无
*******************************************************************************/
void MQTT_Client_Publish(const char *topic, const char *msg)
{
	MQTT_PACKET_STRUCTURE mqtt_packet = {NULL, 0, 0, 0};

	if (MQTT_PacketPublish(MQTT_PUBLISH_ID, topic, msg, strlen(msg), MQTT_QOS_LEVEL0, 0, 1, &mqtt_packet) == 0)
	{
		ESP8266_SendData(mqtt_packet._data, mqtt_packet._len);
		MQTT_DeleteBuffer(&mqtt_packet);
	}
}

/*******************************************************************************
* 函数名：MQTT_Client_Subscribe
* 描述  ：根据订阅类型生成并订阅对应主题
* 输入  ：Sub-Dev_Att_Rep 订阅 command；Dev_Att_Acq 订阅 reply
* 输出  ：无
*******************************************************************************/
void MQTT_Client_Subscribe(u8 Sub)
{
	MQTT_PACKET_STRUCTURE mqtt_packet = {NULL, 0, 0, 0};
	char topic_buf[56];
	const char *topic = topic_buf;

	switch (Sub)
	{
		case Dev_Att_Rep:
			snprintf(topic_buf, sizeof(topic_buf), "room/%s/command", DEVICEID);
			UsartPrintf(USART_DEBUG, "Subscribe Topic: %s\r\n", topic_buf);
			break;
		case Dev_Att_Acq:
			snprintf(topic_buf, sizeof(topic_buf), "room/%s/reply", DEVICEID);
			UsartPrintf(USART_DEBUG, "Subscribe Topic: %s\r\n", topic_buf);
			break;
		default:
			break;
	}

	if (MQTT_PacketSubscribe(MQTT_SUBSCRIBE_ID, MQTT_QOS_LEVEL0, &topic, 1, &mqtt_packet) == 0)
	{
		ESP8266_SendData(mqtt_packet._data, mqtt_packet._len);	// 发送 MQTT SUBSCRIBE 报文
		MQTT_DeleteBuffer(&mqtt_packet);
	}
}

/*******************************************************************************
* 函数名：MQTT_Client_RevPro
* 描述  ：解析下行 MQTT 命令，控制设备并将执行结果加入待发送应答
* 输入  ：cmd-ESP8266 接收到的 MQTT 报文
* 输出  ：无
*******************************************************************************/
static void MQTT_Client_SendCmdAck(const char *cmd_id, const char *act, int val, int result)
{
	char topic[48];
	char payload[384];
	int n;

	coolingFan = CoolingFan_GetState();
	led = Led_GetState();
	heater = Heater_GetState();
	humidifier = Humidifier_GetState();
	dehumidifyingFan = DehumidifyingFan_GetState();
	sprintf(topic, "room/%s/ack", DEVICEID);
	n = snprintf(payload, sizeof(payload),
		"{\"cmdId\":\"%s\",\"dev\":\"%s\",\"act\":\"%s\",\"val\":%d,\"result\":%d,\"coolingFan\":%d,\"led\":%d,\"heater\":%d,\"humidifier\":%d,\"dehumidifyingFan\":%d,\"mode\":%d}",
		cmd_id ? cmd_id : "", DEVICEID, act ? act : "", val, result, coolingFan, led, heater, humidifier, dehumidifyingFan, Control_GetMode());
	if (n > 0 && n < (int)sizeof(payload))
	{
		UsartPrintf(USART_DEBUG, "ack topic: %s, payload: %s\r\n", topic, payload);
		MQTT_Client_Publish(topic, payload);
	}
}

void MQTT_Client_FlushCmdAck(void)
{
	if (!cmd_ack_pending)
	{
		return;
	}
	cmd_ack_pending = 0;
	Delay_ms(50);
	MQTT_Client_SendCmdAck(pending_ack_cmd_id, pending_ack_act, pending_ack_val, pending_ack_result);
}

static void MQTT_Client_QueueCmdAck(const char *cmd_id, const char *act, int val, int result)
{
	memset(pending_ack_cmd_id, 0, sizeof(pending_ack_cmd_id));
	memset(pending_ack_act, 0, sizeof(pending_ack_act));
	if (cmd_id != NULL)
	{
		strncpy(pending_ack_cmd_id, cmd_id, sizeof(pending_ack_cmd_id) - 1);
	}
	if (act != NULL)
	{
		strncpy(pending_ack_act, act, sizeof(pending_ack_act) - 1);
	}
	pending_ack_val = val;
	pending_ack_result = result;
	cmd_ack_pending = 1;
}

void MQTT_Client_RevPro(unsigned char *cmd)
{
	char *req_payload = NULL;
	char *cmdid_topic = NULL;
	unsigned short req_len = 0;
	unsigned char type = 0;
	short result = 0;

	type = MQTT_UnPacketRecv(cmd);

	switch (type)
	{
		case MQTT_PKT_CMD:	// 收到下行命令
			result = MQTT_UnPacketCmd(cmd, &cmdid_topic, &req_payload, &req_len);	// 解析主题和命令载荷

			if (result == 0)
			{
				char payload_buf[256];
				cJSON *root = NULL;
				const char *act = "";
				const char *cmd_id = "";
				int val = -1;
				int exec_result = 2;

				if (req_len >= sizeof(payload_buf))
				{
					req_len = sizeof(payload_buf) - 1;
				}
				memcpy(payload_buf, req_payload, req_len);
				payload_buf[req_len] = '\0';
				UsartPrintf(USART_DEBUG, "cmdid_topic: %s; req_payload: %s; req_len: %d.\r\n",
					cmdid_topic, payload_buf, req_len);

				root = cJSON_Parse(payload_buf);
				if (root != NULL)
				{
					cJSON *act_item = cJSON_GetObjectItem(root, "act");
					cJSON *val_item = cJSON_GetObjectItem(root, "val");
					cJSON *id_item = cJSON_GetObjectItem(root, "cmdId");

					if (act_item != NULL && act_item->valuestring != NULL)
					{
						act = act_item->valuestring;
					}
					if (id_item != NULL && id_item->valuestring != NULL)
					{
						cmd_id = id_item->valuestring;
					}
					if (val_item != NULL && val_item->type == cJSON_Number
                        && (val_item->valuedouble == 0 || val_item->valuedouble == 1))
					{
						val = val_item->valueint;
					}

					if (act[0] == '\0')
					{
						exec_result = 1;
					}
					else if (val != 0 && val != 1)
					{
						exec_result = 2;
					}
					else if (strcmp(act, "mode") == 0)
                    {
                        Control_SetMode((uint8_t)val, "REMOTE_MODE");
                        exec_result = 0;
                    }
                    else if (strcmp(act, "coolingFan") == 0)
					{
                        Control_SetMode(CONTROL_MANUAL, "REMOTE_SWITCH");
						if (val == 1)
						{
							CoolingFan_ON();
						}
						else
						{
							CoolingFan_OFF();
						}
						coolingFan = CoolingFan_GetState();
						exec_result = (coolingFan == val) ? 0 : 3;
						UsartPrintf(USART_DEBUG, "coolingFan val=%d gpio=%d\r\n", val, coolingFan);
					}
					else if (strcmp(act, "led") == 0)
					{
                        Control_SetMode(CONTROL_MANUAL, "REMOTE_SWITCH");
						if (val == 1)
						{
							Led_ON();
						}
						else
						{
							Led_OFF();
						}
						led = Led_GetState();
						exec_result = (led == val) ? 0 : 3;
						UsartPrintf(USART_DEBUG, "led val=%d gpio=%d\r\n", val, led);
					}
					else if (strcmp(act, "heater") == 0)
					{
                        Control_SetMode(CONTROL_MANUAL, "REMOTE_SWITCH");
						if (val == 1)
						{
							Heater_ON();
						}
						else
						{
							Heater_OFF();
						}

						heater = Heater_GetState();
						exec_result = (heater == val) ? 0 : 3;
						UsartPrintf(USART_DEBUG, "heater val=%d gpio=%d\r\n", val, heater);
					}
					else if (strcmp(act, "humidifier") == 0)
					{
                        Control_SetMode(CONTROL_MANUAL, "REMOTE_SWITCH");
						if (val == 1)
						{
							Humidifier_ON();
						}
						else
						{
							Humidifier_OFF();
						}

						humidifier = Humidifier_GetState();
						exec_result = (humidifier == val) ? 0 : 3;
						UsartPrintf(USART_DEBUG, "humidifier val=%d gpio=%d\r\n", val, humidifier);
					}
					else if (strcmp(act, "dehumidifyingFan") == 0)
					{
                        Control_SetMode(CONTROL_MANUAL, "REMOTE_SWITCH");
						if (val == 1)
						{
							DehumidifyingFan_ON();
						}
						else
						{
							DehumidifyingFan_OFF();
						}

						dehumidifyingFan = DehumidifyingFan_GetState();
						exec_result = (dehumidifyingFan == val) ? 0 : 3;
						UsartPrintf(USART_DEBUG, "dehumidifyingFan val=%d gpio=%d\r\n", val, dehumidifyingFan);
					}
					else
					{
						exec_result = 1;
					}

					MQTT_Client_QueueCmdAck(cmd_id, act, val < 0 ? 0 : val, exec_result);
					cJSON_Delete(root);
					if (exec_result == 0)
					{
						report_asap = 1;
					}
				}
				else
				{
					UsartPrintf(USART_DEBUG, "WARN: command JSON parse failed\r\n");
					MQTT_Client_QueueCmdAck("", "", 0, 2);
				}
			}
			break;

		case MQTT_PKT_PUBACK:	// PUBLISH 报文的确认应答
			if (MQTT_UnPacketPublishAck(cmd) == 0)
				UsartPrintf(USART_DEBUG, "Tips:	MQTT Publish Send OK\r\n");
			break;

		default:
			UsartPrintf(USART_DEBUG, "Tips:	default\r\n");
			result = -1;
			break;
	}

	ESP8266_Clear();	// 清空 ESP8266 接收缓冲区

	if (type == MQTT_PKT_CMD || type == MQTT_PKT_PUBLISH)
	{
		MQTT_FreeBuffer(cmdid_topic);
		MQTT_FreeBuffer(req_payload);
	}
}
