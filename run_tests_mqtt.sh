#!/bin/bash
set -e

# --- Parâmetros configuráveis via linha de comandos ---
# Uso: ./run_testes_mqtt.sh <clientes> <recetores> <qos> <payload_size> <mensagens> <intervalo>
NUM_CLIENTS=${1:-3}       # Número de nós clientes (omissão: 3)
NUM_RECEIVERS=${2:-2}     # Número de nós recetores (omissão: 2)
QOS=${3:-1}               # Nível de QoS: 0, 1 ou 2 (omissão: 1)
PAYLOAD_SIZE=${4:-85}     # Tamanho do payload em bytes: 85 ou 850 (omissão: 85)
COUNT=${5:-20}            # Mensagens por cliente (omissão: 20)
INTERVAL=${6:-0.2}        # Intervalo entre mensagens em segundos (omissão: 0.2)

HOST="localhost"
TOPIC="sensor/dados"

# Cria a pasta organizada por configuração dentro de Logs_MQTT/
PASTA_LOGS="Logs_MQTT/${NUM_CLIENTS}cli_${NUM_RECEIVERS}rec_qos${QOS}_${PAYLOAD_SIZE}B"
mkdir -p "$PASTA_LOGS"

PIDS_RECEIVERS=()

limpar() {
    echo ""
    echo "=== A encerrar recetores e broker ==="
    for pid in "${PIDS_RECEIVERS[@]}"; do
        kill -SIGINT "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    done
    sudo pkill mosquitto > /dev/null 2>&1 || true
    echo "Todos os CSVs foram guardados em: $PASTA_LOGS/"
}
trap limpar EXIT

echo "1. A iniciar Broker Mosquitto..."
(cd MQTT_broker && make run > /dev/null 2>&1) &
sleep 2

echo "2. A iniciar $NUM_RECEIVERS nós recetores (node_receiver_mqtt.py)..."
for r in $(seq 1 "$NUM_RECEIVERS"); do
    OUT_REC="$PASTA_LOGS/receiver_${r}_qos${QOS}_${PAYLOAD_SIZE}B.csv"
    python3 node_receiver_mqtt.py --host "$HOST" --topic "$TOPIC" --qos "$QOS" --output "$OUT_REC" > /dev/null &
    PIDS_RECEIVERS+=($!)
done
sleep 1

echo "3. A lançar $NUM_CLIENTS nós clientes (node_client.py) em paralelo..."
PIDS_CLIENTS=()
for c in $(seq 1 "$NUM_CLIENTS"); do
    OUT_CLI="$PASTA_LOGS/client_${c}_qos${QOS}_${PAYLOAD_SIZE}B.csv"
    python3 node_client.py --protocol mqtt --host "$HOST" --topic "$TOPIC" \
        --qos "$QOS" --payload-size "$PAYLOAD_SIZE" --count "$COUNT" \
        --interval "$INTERVAL" --output "$OUT_CLI" &
    PIDS_CLIENTS+=($!)
done

# Aguarda que todos os clientes terminem de enviar e recebam as confirmações
for pid in "${PIDS_CLIENTS[@]}"; do
    wait "$pid"
done

# Pequena pausa para garantir que as últimas mensagens chegam aos recetores
sleep 1
echo "=== Teste concluído com sucesso! ==="