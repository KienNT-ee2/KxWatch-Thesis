import 'dart:convert';
import 'package:flutter/foundation.dart';
import 'package:mqtt_client/mqtt_client.dart';
import 'package:mqtt_client/mqtt_server_client.dart';
import '../providers/data_provider.dart';

class MqttService {
  late MqttServerClient client;
  final DataProvider dataProvider;

  MqttService({required this.dataProvider});

  Future<void> connect() async {
    client = MqttServerClient('test.mosquitto.org', 'flutter_client_${DateTime.now().millisecondsSinceEpoch}');
    client.port = 1883;
    client.keepAlivePeriod = 60;
    client.onDisconnected = onDisconnected;
    client.onConnected = onConnected;
    client.onSubscribed = onSubscribed;

    final connMess = MqttConnectMessage()
        .withClientIdentifier('flutter_client_${DateTime.now().millisecondsSinceEpoch}')
        .withWillQos(MqttQos.atLeastOnce);
    client.connectionMessage = connMess;

    try {
      if (kDebugMode) {
        print('Connecting to MQTT broker...');
      }
      await client.connect();
    } catch (e) {
      if (kDebugMode) {
        print('Exception: $e');
      }
      client.disconnect();
    }

    if (client.connectionStatus!.state == MqttConnectionState.connected) {
      if (kDebugMode) {
        print('Connected to MQTT broker');
      }
      const topic = 'wearable/health';
      client.subscribe(topic, MqttQos.atMostOnce);

      client.updates!.listen((List<MqttReceivedMessage<MqttMessage>> c) {
        final MqttPublishMessage recMess = c[0].payload as MqttPublishMessage;
        final String pt = MqttPublishPayload.bytesToStringAsString(recMess.payload.message);

        if (kDebugMode) {
          print('Received message: $pt from topic: ${c[0].topic}');
        }

        try {
          final Map<String, dynamic> jsonData = jsonDecode(pt);
          dataProvider.updateFromJson(jsonData);
        } catch (e) {
          if (kDebugMode) {
            print('Error parsing JSON: $e');
          }
        }
      });
    } else {
      if (kDebugMode) {
        print('Failed to connect, status is ${client.connectionStatus}');
      }
      client.disconnect();
    }
  }

  void onConnected() {
    if (kDebugMode) {
      print('MQTT_LOGs:: Connected');
    }
  }

  void onDisconnected() {
    if (kDebugMode) {
      print('MQTT_LOGs:: Disconnected');
    }
  }

  void onSubscribed(String topic) {
    if (kDebugMode) {
      print('MQTT_LOGs:: Subscribed to topic $topic');
    }
  }
}
