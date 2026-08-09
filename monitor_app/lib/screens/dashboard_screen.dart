import 'package:flutter/material.dart';
import 'package:provider/provider.dart';

import '../providers/data_provider.dart';
import '../widgets/metric_card.dart';

class DashboardScreen extends StatelessWidget {
  const DashboardScreen({super.key});

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      backgroundColor: const Color(0xFFF5F7FA),
      appBar: AppBar(
        title: const Text(
          'Health Monitor',
          style: TextStyle(fontWeight: FontWeight.bold, color: Colors.black87),
        ),
        backgroundColor: Colors.transparent,
        elevation: 0,
        centerTitle: true,
      ),
      body: Consumer<DataProvider>(
        builder: (context, dataProvider, child) {
          final data = dataProvider.data;
          return Padding(
            padding: const EdgeInsets.all(16.0),
            child: GridView.count(
              crossAxisCount: 2,
              crossAxisSpacing: 16.0,
              mainAxisSpacing: 16.0,
              childAspectRatio: 0.85,
              children: [
                MetricCard(
                  title: 'Heart Rate',
                  value: data.heartRate.toString(),
                  unit: 'bpm',
                  icon: Icons.favorite,
                  color: const Color(0xFFFF4B4B),
                ),
                MetricCard(
                  title: 'SpO2',
                  value: data.spo2.toString(),
                  unit: '%',
                  icon: Icons.air,
                  color: const Color(0xFF4B7BFF),
                ),
                MetricCard(
                  title: 'Blood Pressure',
                  value: data.bloodPressure,
                  unit: 'mmHg',
                  icon: Icons.water_drop,
                  color: const Color(0xFF9B4BFF),
                ),
                MetricCard(
                  title: 'Steps',
                  value: data.steps.toString(),
                  unit: 'steps',
                  icon: Icons.directions_walk,
                  color: const Color(0xFF4CAF50),
                ),
              ],
            ),
          );
        },
      ),
    );
  }
}
