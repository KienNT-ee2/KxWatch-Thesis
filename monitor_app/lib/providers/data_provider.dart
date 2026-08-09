import 'package:flutter/material.dart';
import '../models/health_data.dart';

class DataProvider extends ChangeNotifier {
  HealthData _data = HealthData();

  HealthData get data => _data;

  void updateFromJson(Map<String, dynamic> json) {
    _data = HealthData.fromJson(json);
    notifyListeners();
  }
}
