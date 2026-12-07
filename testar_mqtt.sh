#!/bin/bash
set -e

TOPIC="sensor/dados"
HOST="localhost"

limpar() {
    echo ""
    echo "=== A encerrar processos de teste ==="
    if [ -n "$PID_RECEIVER" ]; then
        kill -SIGINT "$PID_RECEIVER" 2>/dev/null || true
        wait "$PID_RECEIVER" 2>/dev/null || true
    fi
    sudo pkill mosquitto > /dev/null 2>&1 || true
    echo "Broker e nós encerrados com sucesso."
}
trap limpar EXIT

echo "1. A iniciar o Broker Mosquitto..."
(cd MQTT_broker && make run > /dev/null 2>&1) &
sleep 2

echo "2. A iniciar o Recetor MQTT (receiver_mqtt.py)..."
python3 receiver_mqtt.py --host "$HOST" --topic "$TOPIC" --qos 1 --output "results_receiver_qos1.csv" &
PID_RECEIVER=$!
sleep 1

echo "3. A enviar mensagem de teste: 'Hello world, testing MQTT'..."
mosquitto_pub -h "$HOST" -t "$TOPIC" -q 1 -m "Hello world, testing MQTT"
sleep 1

echo "4. A iniciar o Nó Sensor (node_client.py) com 5 mensagens..."
python3 node_client.py --protocol mqtt --host "$HOST" --topic "$TOPIC" --qos 1 --count 5 --interval 0.2

echo "5. A executar teste Round-Trip ('aaaaa') com RT_mqtt.py..."
python3 RT_mqtt.py --role ambos --host "$HOST" --qos 1 --count 5 --interval 0.2

sleep 1
echo "=== Teste concluído! ==="