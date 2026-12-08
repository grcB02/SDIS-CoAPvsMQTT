#!/usr/bin/env python3
"""
node_client.py - Nó sensor (cliente) para comparar CoAP e MQTT.

O nó envia N mensagens com um tamanho fixo (em bytes) e, para cada uma,
regista no CSV o instante de envio, o instante da confirmação (quando existe)
e o tempo de ida e volta (RTT) em milissegundos.

Formato do payload (texto ASCII):
    "<id>;<t_send>;" seguido de '#' até ao tamanho pedido
    exemplo (20 bytes): "7;1764508421.123456;"  -> "7;1764508421.123456;#" ...
O servidor (subscritor MQTT ou servidor CoAP) só precisa de fazer
payload.split(";") para obter o id e o t_send e calcular a latência.
Atenção: para a latência num só sentido os relógios das máquinas têm de estar
sincronizados (NTP). O RTT medido aqui no nó não precisa disso.

Exemplos:
    python node_client.py --protocol mqtt --host 192.168.1.10 --qos 1 --payload-size 85 --count 100
    python node_client.py --protocol coap --host 192.168.1.20 --confirmable --payload-size 850 --count 100
"""

import argparse
import asyncio
import csv
import threading
import time

# Portas por omissão de cada protocolo
DEFAULT_PORTS = {"mqtt": 1883, "coap": 5683}

# Tempo máximo (segundos) à espera de uma confirmação/resposta
ACK_TIMEOUT = 10.0


# ---------------------------------------------------------------------------
# Funções auxiliares
# ---------------------------------------------------------------------------

def build_payload(msg_id, size):
    """Cria o payload "id;t_send;" com enchimento até 'size' bytes.

    Devolve (payload_em_bytes, t_send).
    """
    t_send = time.time()
    header = f"{msg_id};{t_send:.6f};"
    if len(header) > size:
        # Se o tamanho pedido for menor que o cabeçalho, enviamos só o cabeçalho
        print(f"[aviso] payload-size {size} < cabeçalho ({len(header)} B); a usar {len(header)} B")
        return header.encode("ascii"), t_send
    padding = "#" * (size - len(header))
    return (header + padding).encode("ascii"), t_send


def make_row(msg_id, args, mode, t_send, t_ack):
    """Cria uma linha (dicionário) para o CSV."""
    if t_ack is None:
        rtt_ms = ""
        t_ack_str = ""
    else:
        rtt_ms = f"{(t_ack - t_send) * 1000:.3f}"
        t_ack_str = f"{t_ack:.6f}"
    return {
        "id": msg_id,
        "protocol": args.protocol,
        "payload_size": args.payload_size,
        "mode": mode,
        "t_send": f"{t_send:.6f}",
        "t_ack": t_ack_str,
        "rtt_ms": rtt_ms,
    }


def save_csv(rows, filename):
    """Grava a lista de linhas no ficheiro CSV."""
    fields = ["id", "protocol", "payload_size", "mode", "t_send", "t_ack", "rtt_ms"]
    with open(filename, "w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=fields)
        writer.writeheader()
        writer.writerows(rows)
    print(f"Resultados gravados em {filename} ({len(rows)} linhas)")


def print_summary(rows):
    """Mostra um pequeno resumo no ecrã (RTT médio, mínimo e máximo)."""
    rtts = [float(r["rtt_ms"]) for r in rows if r["rtt_ms"] != ""]
    lost = len(rows) - len(rtts)
    if rtts:
        print(f"RTT (ms): média={sum(rtts) / len(rtts):.3f}  "
              f"mín={min(rtts):.3f}  máx={max(rtts):.3f}  "
              f"confirmadas={len(rtts)}  sem confirmação={lost}")
    else:
        print(f"Nenhuma confirmação recebida ({lost} mensagens sem RTT).")


# ---------------------------------------------------------------------------
# MQTT (paho-mqtt, API v2)
# ---------------------------------------------------------------------------

def run_mqtt(args):
    import paho.mqtt.client as mqtt

    mode = f"qos{args.qos}"

    # Dicionários partilhados entre o programa principal e a thread do paho
    mid_to_id = {}      # mid do paho -> id da nossa mensagem
    ack_times = {}      # id da nossa mensagem -> instante do PUBACK/PUBCOMP
    lock = threading.Lock()
    connected = threading.Event()

    def on_connect(client, userdata, flags, reason_code, properties):
        if reason_code == 0:
            print(f"Ligado ao broker MQTT {args.host}:{args.port}")
            connected.set()
        else:
            print(f"Falha na ligação ao broker: {reason_code}")

    def on_publish(client, userdata, mid, reason_code, properties):
        # QoS 1: chamado ao receber o PUBACK
        # QoS 2: chamado ao receber o PUBCOMP (fim do handshake de 4 passos)
        # QoS 0: chamado logo que a mensagem sai pelo socket (não há ACK)
        t_ack = time.time()
        with lock:
            msg_id = mid_to_id.get(mid)
            if msg_id is not None:
                ack_times[msg_id] = t_ack

    # time.time_ns() garante IDs únicos mesmo quando vários nós arrancam no mesmo milissegundo
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=f"node-{time.time_ns()}")
    client.on_connect = on_connect
    client.on_publish = on_publish

    client.connect(args.host, args.port, keepalive=60)
    client.loop_start()  # o paho trata da rede numa thread à parte

    if not connected.wait(timeout=ACK_TIMEOUT):
        client.loop_stop()
        raise SystemExit("Não foi possível ligar ao broker MQTT.")

    sent = []  # lista de (id, t_send)
    for msg_id in range(1, args.count + 1):
        payload, t_send = build_payload(msg_id, args.payload_size)
        # O lock garante que o on_publish não corre antes de guardarmos o mid
        with lock:
            info = client.publish(args.topic, payload, qos=args.qos)
            mid_to_id[info.mid] = msg_id
        sent.append((msg_id, t_send))
        print(f"[MQTT] enviada msg {msg_id} ({len(payload)} B, {mode})")
        time.sleep(args.interval)

    # Esperar pelas confirmações que ainda faltam (só QoS 1 e 2)
    if args.qos > 0:
        deadline = time.time() + ACK_TIMEOUT
        while time.time() < deadline:
            with lock:
                if len(ack_times) >= len(sent):
                    break
            time.sleep(0.05)

    client.loop_stop()
    client.disconnect()

    # Construir as linhas do CSV
    rows = []
    for msg_id, t_send in sent:
        # Em QoS 0 não existe confirmação, por isso t_ack fica vazio
        t_ack = ack_times.get(msg_id) if args.qos > 0 else None
        rows.append(make_row(msg_id, args, mode, t_send, t_ack))
    return rows


# ---------------------------------------------------------------------------
# CoAP (aiocoap)
# ---------------------------------------------------------------------------

async def run_coap_async(args):
    import aiocoap

    mode = "CON" if args.confirmable else "NON"
    uri = f"coap://{args.host}:{args.port}{args.resource}"

    context = await aiocoap.Context.create_client_context()
    print(f"A enviar para {uri} ({mode})")

    rows = []
    for msg_id in range(1, args.count + 1):
        payload, t_send = build_payload(msg_id, args.payload_size)
        # Usamos POST: o servidor responde 2.04 Changed e guarda a leitura
        request = aiocoap.Message(code=aiocoap.POST, uri=uri, payload=payload)
        # CON = confirmável (com ACK e retransmissões), NON = não confirmável
        if hasattr(aiocoap, "Reliable"):
            # versões recentes do aiocoap (>= 0.4.17)
            request.transport_tuning = aiocoap.Reliable if args.confirmable else aiocoap.Unreliable
        else:
            # versões mais antigas
            request.mtype = aiocoap.CON if args.confirmable else aiocoap.NON
        t_ack = None
        try:
            # Em CON a resposta vem no ACK (piggybacked) ou logo a seguir;
            # em NON o servidor responde com outra mensagem NON.
            response = await asyncio.wait_for(context.request(request).response, ACK_TIMEOUT)
            t_ack = time.time()
            print(f"[CoAP] msg {msg_id} ({len(payload)} B) -> {response.code}")
        except asyncio.TimeoutError:
            print(f"[CoAP] msg {msg_id}: sem resposta (timeout)")
        except Exception as e:
            print(f"[CoAP] msg {msg_id}: erro {e}")
        rows.append(make_row(msg_id, args, mode, t_send, t_ack))
        await asyncio.sleep(args.interval)

    await context.shutdown()
    return rows


def run_coap(args):
    return asyncio.run(run_coap_async(args))


# ---------------------------------------------------------------------------
# Argumentos da linha de comandos
# ---------------------------------------------------------------------------

def parse_args():
    parser = argparse.ArgumentParser(description="Nó sensor para testes CoAP vs MQTT")
    parser.add_argument("--protocol", choices=["coap", "mqtt"], required=True,
                        help="protocolo a usar")
    parser.add_argument("--host", default="localhost",
                        help="endereço do broker MQTT ou do servidor CoAP")
    parser.add_argument("--port", type=int, default=None,
                        help="porta (por omissão 1883 para MQTT e 5683 para CoAP)")
    parser.add_argument("--qos", type=int, choices=[0, 1, 2], default=0,
                        help="QoS do MQTT (0, 1 ou 2)")
    # --confirmable e --non são mutuamente exclusivos; por omissão usa CON
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--confirmable", dest="confirmable", action="store_true", default=True,
                       help="CoAP com mensagens confirmáveis (CON) - por omissão")
    group.add_argument("--non", dest="confirmable", action="store_false",
                       help="CoAP com mensagens não confirmáveis (NON)")
    parser.add_argument("--payload-size", type=int, default=85,
                        help="tamanho do payload em bytes (ex: 85 ou 850)")
    parser.add_argument("--count", type=int, default=10,
                        help="número de mensagens a enviar")
    parser.add_argument("--interval", type=float, default=1.0,
                        help="intervalo entre mensagens em segundos")
    parser.add_argument("--topic", default="sensor/dados",
                        help="tópico MQTT")
    parser.add_argument("--resource", default="/sensor",
                        help="recurso CoAP (ex: /sensor)")
    parser.add_argument("--output", default=None,
                        help="ficheiro CSV de saída (por omissão gera um nome automático)")
    args = parser.parse_args()

    # Escolher a porta por omissão de acordo com o protocolo
    if args.port is None:
        args.port = DEFAULT_PORTS[args.protocol]

    # Nome automático do CSV, ex: results_mqtt_qos1_85B.csv
    if args.output is None:
        if args.protocol == "mqtt":
            mode = f"qos{args.qos}"
        else:
            mode = "con" if args.confirmable else "non"
        args.output = f"results_{args.protocol}_{mode}_{args.payload_size}B.csv"
    return args


def main():
    args = parse_args()
    if args.protocol == "mqtt":
        rows = run_mqtt(args)
    else:
        rows = run_coap(args)
    save_csv(rows, args.output)
    print_summary(rows)


if __name__ == "__main__":
    main()